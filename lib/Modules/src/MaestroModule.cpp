#include "MaestroModule.hpp"

#include <AnimationCommands.hpp>
#include <AstrOsCommandLog.h>
#include <AstrOsStorageManager.hpp>
#include <AstrOsUtility.h>

#include <AstrOsServoUtils.hpp>
#include <AstrOsUtility.h>
#include <AstrOsUtility_ESP.h>
#include <RandomSpanAdmission.hpp>
#include <SerialModule.hpp>
#include <driver/uart.h>
#include <esp_log.h>
#include <esp_system.h>
#include <string.h>

static const char *TAG = "MaestroModule";
static const int RX_BUF_SIZE = 1024;

// T-003 lock/queue timing. Command paths (task context) may block on these;
// CheckServos (esp_timer task) never does -- every take there is zero-wait.
static const int SEND_MUTEX_WAIT_MS = 100;
static const int SEND_MUTEX_ATTEMPTS = 20; // ~2.2 s worst case, then ESP_LOGE and the operation returns
static const int STATE_MUTEX_WAIT_MS = 50;
static const int SEND_QUEUE_WAIT_MS = 500;

MaestroModule::MaestroModule(QueueHandle_t serialQueue, int idx, int baudRate)
{

    this->idx = idx;
    this->baudRate = baudRate;
    this->serialQueue = serialQueue;

    // Either handle missing => IsValid() is false and the creator must drop
    // this instance (loadMaestroConfigs does). Nothing else guards the handles.
    this->mutex = xSemaphoreCreateMutex();
    if (this->mutex == NULL)
    {
        ESP_LOGE(TAG, "Failed to create send mutex for module %d", idx);
        return;
    }

    this->stateMutex = xSemaphoreCreateMutex();
    if (this->stateMutex == NULL)
    {
        ESP_LOGE(TAG, "Failed to create state mutex for module %d", idx);
        vSemaphoreDelete(this->mutex);
        this->mutex = nullptr;
        return;
    }
}

MaestroModule::~MaestroModule()
{
    // Runs when the last shared_ptr drops, so no task can be blocked on
    // these handles (a blocked task would hold a shared_ptr).
    if (this->stateMutex != nullptr)
    {
        vSemaphoreDelete(this->stateMutex);
    }
    if (this->mutex != nullptr)
    {
        vSemaphoreDelete(this->mutex);
    }
}

bool MaestroModule::IsValid() const
{
    return this->mutex != nullptr && this->stateMutex != nullptr;
}

void MaestroModule::UpdateConfig(QueueHandle_t serialQueue, int baudRate)
{
    bool configChanged = false;

    while (!configChanged)
    {
        // don't update config while we are sending commands to servos
        if (xSemaphoreTake(this->mutex, 100 / portTICK_PERIOD_MS))
        {

            ESP_LOGI(TAG, "Updating Maestro module %d config, old buad: %d, new baud %d", this->idx, this->baudRate,
                     baudRate);

            this->serialQueue = serialQueue;
            this->baudRate = baudRate;

            configChanged = true;
            xSemaphoreGive(this->mutex);
        }
        else
        {
            vTaskDelay(10 / portTICK_PERIOD_MS);
        }
    }
}

void MaestroModule::LoadConfig()
{
    this->loading = true;

    ESP_LOGI(TAG, "Loading Maestro servos for module %d", this->idx);

    // loadMaestroServos copies straight into channels[], so the file read is
    // under stateMutex as well (a local copy would cost ~1 KB of main-task
    // stack). Boot / RELOAD_CONFIG path only. Meanwhile: CheckServos skips
    // ticks (zero-wait take); slider moves are dropped silently by the
    // `loading` guard in SetServoPosition; a script command waits up to
    // STATE_MUTEX_WAIT_MS and then applies or drops with a WARN (or, on a channel
    // the new config disables, is ignored, T-015); Panic waits the same and then
    // sends its offs from an unlocked read of `enabled`.
    // The copy below resets `on` for every parsed channel, so PlanReload reads
    // first which servos were energized (one the new config disables, or that
    // homing fails to re-arm, is otherwise never released: CheckServos sends their
    // offs, T-010) and which outputs a command or the slider drove (T-015): one the
    // new config keeps as a disabled output keeps its level otherwise, so homing
    // drives it to its off level once; one it makes a disabled servo joins the
    // pending releases instead. A new config also re-arms the disabled-channel
    // warning. An output driven before the controller last booted isn't known.
    std::string releaseTimes;
    uint32_t driveOff = 0;
    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) == pdTRUE)
    {
        ReloadPlan plan = PlanReload(channels, 24, [this](servo_channel *loaded, int count)
                                     { AstrOs_Storage.loadMaestroServos(this->idx, loaded, count); });
        pendingReloadRelease |= plan.release;
        driveOff = plan.driveOff;
        disabledWarned = 0;
        releaseTimes = FormatReleaseTimes(channels, 24);
        xSemaphoreGive(this->stateMutex);
        ESP_LOGI(TAG, "Maestro module %d release times: %s", this->idx, releaseTimes.c_str());
    }
    else
    {
        ESP_LOGE(TAG, "LoadConfig: state mutex timeout on module %d, config not loaded, homing with previous config",
                 this->idx);
    }

    this->HomeServos(driveOff);

    this->loading = false;
}

void MaestroModule::QueueCommand(uint8_t *cmd)
{
    ASTROS_LOG_CMD(TAG, "Queueing servo command => %s", cmd);
    MaestroCommand servoCmd = MaestroCommand(std::string(reinterpret_cast<char *>(cmd)));

    if (servoCmd.channel > 23 || servoCmd.channel < 0)
    {
        ESP_LOGE(TAG, "Invalid channel %d on module %d, command: %.64s", servoCmd.channel, this->idx,
                 reinterpret_cast<char *>(cmd));
        return;
    }

    int ch = servoCmd.channel;

    // One send-mutex hold across the state update and every frame, so a
    // concurrent CheckServos or Panic cannot slip an off between our frames.
    if (!this->takeSendMutex())
    {
        ESP_LOGE(TAG, "QueueCommand: dropping command for channel %d on module %d", ch, this->idx);
        return;
    }

    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG, "QueueCommand: state mutex timeout, dropping command for channel %d on module %d", ch, this->idx);
        xSemaphoreGive(this->mutex);
        return;
    }

    // "Disabled" means a script never moves the channel (T-015). The slider
    // (SetServoPosition) still does. Warned once per channel per config, so a
    // burst on a disabled channel doesn't hold up this queue task; logged after
    // both locks are released.
    if (!channels[ch].enabled)
    {
        bool first = MarkDisabledWarned(this->disabledWarned, ch);
        xSemaphoreGive(this->stateMutex);
        xSemaphoreGive(this->mutex);
        if (first)
        {
            ESP_LOGW(TAG,
                     "QueueCommand: channel %d on module %d is disabled, commands for it are ignored until a config "
                     "enables it (first: %.64s)",
                     ch, this->idx, reinterpret_cast<char *>(cmd));
        }
        return;
    }

    // set channel requested position to percentage of max - min taking into account inverted
    int requestPos = servoCmd.position;

    // if it's not a servo it's an on/off GPIO
    if (!channels[ch].isServo)
    {
        channels[ch].requestedPos = requestPos >= 1500 ? 2500 : 500;
    }
    else if (requestPos < 0)
    {
        channels[ch].requestedPos = channels[ch].home;
    }
    else
    {
        if (channels[ch].inverted)
        {
            requestPos = 100 - requestPos;
        }
        channels[ch].requestedPos = GetRelativeRequestedPosition(channels[ch].minPos, channels[ch].maxPos, requestPos);
    }

    // Limits the Maestro currently holds for this channel; restored by
    // reconcileLimits for any frame that fails to go out.
    int oldSpeed = channels[ch].speed;
    int oldAccel = channels[ch].acceleration;

    channels[ch].currentPos = 0;
    channels[ch].speed = servoCmd.speed;
    channels[ch].acceleration = servoCmd.acceleration;
    channels[ch].on = true;

    // Snapshot what the log and the frames need, then release the state lock
    // before any enqueue (never hold stateMutex across a blocking call).
    int minPos = channels[ch].minPos;
    int maxPos = channels[ch].maxPos;
    int target = channels[ch].requestedPos;
    // A digital output takes no speed/accel, so it gets no pre-position
    // frame (which, before T-006, blipped it LOW ahead of every level).
    int lastPos = channels[ch].isServo ? channels[ch].lastPos : -1;
    bool inverted = channels[ch].inverted;

    xSemaphoreGive(this->stateMutex);

    ASTROS_LOG_CMD(
        TAG,
        "Setting servo %d on module %d (min: %d, max: %d) to %d, cmd: %d. speed: %d. accel: %d. inverted: %d. "
        "lastPos: %d",
        ch, this->idx, minPos, maxPos, target, servoCmd.position, servoCmd.speed, servoCmd.acceleration, inverted,
        lastPos);

    SendStage stage = this->setServoPosition(ch, target, lastPos, servoCmd.speed, servoCmd.acceleration);
    if (stage == SendStage::Target)
    {
        this->recordLastPos(ch, target);
    }
    else
    {
        ESP_LOGE(TAG,
                 "QueueCommand: frame not queued (serial queue full or no memory) after stage %d of 4, move for "
                 "channel %d on module %d incomplete (still tracked on)",
                 static_cast<int>(stage), ch, this->idx);
        this->reconcileLimits(ch, stage, oldSpeed, oldAccel);
    }

    xSemaphoreGive(this->mutex);
}

void MaestroModule::SetServoPosition(int channel, int ms)
{
    if (this->loading)
    {
        return;
    }

    // Validate as int: the caller parses the channel from text, and narrowing
    // to uint8_t before this check would wrap 256 to 0 and -1 to 255.
    if (channel < 0 || channel > 23)
    {
        ESP_LOGE(TAG, "Invalid channel %d on module %d (slider, %d us)", channel, this->idx, ms);
        return;
    }

    if (!this->takeSendMutex())
    {
        ESP_LOGE(TAG, "SetServoPosition: dropping move for channel %d on module %d", channel, this->idx);
        return;
    }

    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG, "SetServoPosition: state mutex timeout, dropping move for channel %d on module %d", channel,
                 this->idx);
        xSemaphoreGive(this->mutex);
        return;
    }

    // No `enabled` check: the test slider moves a disabled channel by design
    // (T-015, Jeff), where QueueCommand ignores it.
    // Direct (slider) moves arrive as a stream at full speed. Arm release
    // tracking on every one, as QueueCommand does for an enabled channel: each re-arm just
    // resets the clock, so CheckServos turns the servo off one deadline (the
    // channel's release time at full speed, 5 s by default) after the *last* message and never mid-drag. Deliberately
    // no INFO log here -- it would spam the monitor at drag rate.
    int oldSpeed = channels[channel].speed;
    int oldAccel = channels[channel].acceleration;

    channels[channel].currentPos = 0;
    channels[channel].speed = 0;
    channels[channel].acceleration = 0;
    channels[channel].on = true;

    xSemaphoreGive(this->stateMutex);

    SendStage stage = this->setServoPosition(static_cast<uint8_t>(channel), ms, -1, 0, 0);
    if (stage == SendStage::Target)
    {
        this->recordLastPos(channel, ms);
    }
    else
    {
        // WARN, not ERROR: a saturated slider drag can hit this at message rate,
        // and the next message re-sends everything. No pre-position frame on
        // this path, so nothing new is moving; reconcile anyway for uniformity.
        ESP_LOGW(TAG,
                 "SetServoPosition: frame not queued (serial queue full or no memory) after stage %d of 3, move for "
                 "channel %d on module %d dropped",
                 static_cast<int>(stage), channel, this->idx);
        this->reconcileLimits(channel, stage, oldSpeed, oldAccel);
    }

    xSemaphoreGive(this->mutex);
}

bool MaestroModule::GetChannelSnapshot(int channel, MaestroChannelSnapshot *out)
{
    if (channel < 0 || channel > 23)
    {
        return false;
    }

    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG, "GetChannelSnapshot: state mutex timeout, channel %d on module %d not read", channel, this->idx);
        return false;
    }

    out->enabled = channels[channel].enabled;
    out->isServo = channels[channel].isServo;
    out->minPos = channels[channel].minPos;
    out->maxPos = channels[channel].maxPos;
    out->home = channels[channel].home;
    out->inverted = channels[channel].inverted;
    out->lastPos = channels[channel].lastPos;

    xSemaphoreGive(this->stateMutex);
    return true;
}

void MaestroModule::Panic()
{
    // Operator kill-switch. Panic is a STOP, not a reset: every enabled servo
    // channel is de-energized (motion halts, holding torque drops); GPIO-type
    // channels are left exactly as they are, because driving one anywhere --
    // its rest state or target 0 -- is itself a state change that could move
    // something. A T-003 command-path operation -- one send-mutex hold across
    // the state read, every off frame, and the state clear -- except that
    // tracking is cleared only AFTER an off was actually queued: the one
    // failure direction that must never happen is a servo left energized
    // while tracking says off. Runs on interfaceResponseQueueTask.
    if (!this->takeSendMutex())
    {
        ESP_LOGE(TAG, "Panic: send mutex timeout on module %d - offs NOT sent", this->idx);
        return;
    }

    bool enabled[24] = {};
    bool haveStateLock = xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) == pdTRUE;
    if (!haveStateLock)
    {
        // Reachable during a config reload: LoadConfig holds stateMutex across
        // its SD read on serviceQueueTask. Every other taker (QueueCommand,
        // SetServoPosition, HomeServos, reconcileLimits) runs under the send
        // mutex we already hold, and CheckServos holds it for microseconds.
        // `enabled` is config-only, written by LoadConfig alone and a single
        // byte, so an unlocked read cannot tear: send the offs anyway. The
        // clear below is still attempted after the sends.
        ESP_LOGW(TAG, "Panic: state mutex timeout on module %d, reading config unlocked and sending offs anyway",
                 this->idx);
    }
    for (size_t i = 0; i < 24; i++)
    {
        enabled[i] = channels[i].enabled && channels[i].isServo;
    }
    if (haveStateLock)
    {
        xSemaphoreGive(this->stateMutex);
    }

    bool queued[24] = {};
    int queuedCount = 0;
    int failedCount = 0;
    for (size_t i = 0; i < 24; i++)
    {
        if (!enabled[i])
        {
            continue;
        }
        EnqueueResult result = this->setServoOff(i, pdMS_TO_TICKS(SEND_QUEUE_WAIT_MS));
        if (result == EnqueueResult::Queued)
        {
            queued[i] = true;
            queuedCount++;
        }
        else
        {
            // Stays exactly as it was: the channel is still `on`, so
            // CheckServos retries within one deadline.
            failedCount++;
            ESP_LOGE(TAG,
                     "Panic: off NOT queued for servo %d on module %d (%s) - stays energized until the timer retry", i,
                     this->idx, result == EnqueueResult::NoMemory ? "no memory" : "serial queue full");
        }
    }

    // Clear tracking only for channels whose off went out. Attempted even if
    // the first take failed: the sends took time and nothing about the clear
    // depends on how `enabled` was read.
    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) == pdTRUE)
    {
        for (size_t i = 0; i < 24; i++)
        {
            if (queued[i])
            {
                channels[i].on = false;
                channels[i].currentPos = 0;
            }
        }
        xSemaphoreGive(this->stateMutex);
    }
    else
    {
        // Physically off, tracking says on. CheckServos sends one redundant
        // off per channel within a deadline and clears it.
        ESP_LOGW(TAG, "Panic: state mutex timeout on module %d after sending offs; tracking clears on the next release",
                 this->idx);
    }

    // Neutral wording: frames are queued, not yet on the wire, and failedCount
    // may be nonzero. The per-channel ERRORs above carry the failures.
    ESP_LOGI(TAG, "Panic: module %d complete, %d off(s) queued, %d failed", this->idx, queuedCount, failedCount);

    xSemaphoreGive(this->mutex);
}

void MaestroModule::HomeServos(uint32_t driveOff)
{
    ESP_LOGI(TAG, "Homing Servos");

    if (!this->takeSendMutex())
    {
        ESP_LOGE(TAG, "HomeServos: send mutex timeout on module %d, servos not homed", this->idx);
        // PlanReload kept these outputs marked driven, so the next reload tries again.
        logDriveOffLost(driveOff, true);
        return;
    }

    // Decide and update state for every channel under stateMutex (PlanHomeMove:
    // the enabled channels, and the disabled outputs to drive off, T-015),
    // remembering what to send; enqueue afterwards with the state lock released.
    HomeMove moves[24] = {};

    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG, "HomeServos: state mutex timeout on module %d, servos not homed", this->idx);
        xSemaphoreGive(this->mutex);
        logDriveOffLost(driveOff, true);
        return;
    }

    for (size_t i = 0; i < 24; i++)
    {
        moves[i] = PlanHomeMove(channels[i], (driveOff & (1u << i)) != 0);
    }

    xSemaphoreGive(this->stateMutex);

    int failed = 0;
    uint32_t driveOffSent = 0;
    uint32_t driveOffFailed = 0;
    for (size_t i = 0; i < 24; i++)
    {
        const HomeMove &move = moves[i];
        if (move.kind == HomeKind::None)
        {
            continue;
        }

        // A servo gets a target-0 frame first, as homing always has. An output
        // gets none (-1), as a command's doesn't: on a Default High output a
        // target-0 frame is a low pulse, its active level (T-015 amendment, Jeff).
        SendStage stage = this->setServoPosition(i, move.targetUs, move.prePositionUs, 0, 0);
        if (stage != SendStage::Target)
        {
            if (move.kind == HomeKind::DriveOff)
            {
                driveOffFailed |= 1u << i;
            }
            else
            {
                failed++;
            }
            this->reconcileLimits(i, stage, move.oldSpeed, move.oldAccel);
            continue;
        }

        if (move.kind != HomeKind::Servo)
        {
            // PlanHomeMove set a servo's lastPos to home. An output records its
            // level now, so a random span reads the level the channel is really
            // at (a Default High output homes at 2500); a driven-off disabled
            // output records it too.
            this->recordLastPos(i, move.targetUs);
        }
        if (move.kind == HomeKind::DriveOff)
        {
            driveOffSent |= 1u << i;
        }
    }

    // PlanHomeMove cleared each drive-off's `on`. Restore it for one that didn't
    // go out, so the next config sync finds the output driven and tries again.
    bool retried = true;
    if (driveOffFailed != 0)
    {
        if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) == pdTRUE)
        {
            for (size_t i = 0; i < 24; i++)
            {
                if (driveOffFailed & (1u << i))
                {
                    channels[i].on = true;
                }
            }
            xSemaphoreGive(this->stateMutex);
        }
        else
        {
            retried = false;
        }
    }

    if (failed > 0)
    {
        ESP_LOGE(TAG, "HomeServos: frames not queued on module %d, %d channel(s) not homed (still tracked on)",
                 this->idx, failed);
    }

    xSemaphoreGive(this->mutex);

    if (driveOffSent != 0)
    {
        ESP_LOGI(TAG, "HomeServos: module %d drove disabled outputs 0x%06X to their off level", this->idx,
                 (unsigned)driveOffSent);
    }
    logDriveOffLost(driveOffFailed, retried);
}

// Names the disabled outputs a reload's drive-off didn't reach (T-015): they keep
// the level a command or the slider left until the drive-off goes out.
void MaestroModule::logDriveOffLost(uint32_t lost, bool retried)
{
    if (lost == 0)
    {
        return;
    }
    if (retried)
    {
        ESP_LOGE(TAG,
                 "HomeServos: module %d could not drive disabled outputs 0x%06X to their off level (retried at the "
                 "next config sync)",
                 this->idx, (unsigned)lost);
    }
    else
    {
        ESP_LOGE(TAG,
                 "HomeServos: module %d could not drive disabled outputs 0x%06X to their off level (not retried: "
                 "state busy)",
                 this->idx, (unsigned)lost);
    }
}

/// @brief Since we can't really know where the servo is actually at
/// and we don't want to keep the servo on all the time, we accumulate
/// elapsed time per channel and turn the servo off once it has had
/// enough time to cover its entire range (worst case, with slack).
/// While a move is active, currentPos serves as the elapsed-ms
/// accumulator; the deadline comes from ServoReleaseDeadlineMs
/// (lib_native/AstrOsUtility/src/AstrOsServoUtils.hpp): the physical
/// worst case for the channel's speed/accel plus 10 %, or the channel's own
/// release time (releaseMs, 5 s by default), whichever is greater (T-005, T-010).
///
/// It also releases the channels a config reload left driven without tracking
/// (pendingReloadRelease: energized servos, T-010, and driven outputs the reload
/// made disabled servos, T-015), via the pure StepReloadRelease.
///
/// Runs on the esp_timer task, so nothing here may block: stateMutex and
/// the send mutex are try-taken with zero wait and the off frame is
/// enqueued with zero timeout. Any failure is retried next tick: a tracked
/// channel stays on, and a reload channel keeps its pending bit. The
/// decision and the enqueue happen under stateMutex so a new command cannot
/// land its target between them.
/// Outcomes are logged only after stateMutex is released: a console line
/// is a multi-ms blocking write, and every channel homed together comes
/// due on the same tick when they share a release time (all of them, at the default), so logging inside
/// the lock would hold it past the command paths' 50 ms wait.
/// @param msSinceLastCheck The time since the last check in milliseconds
void MaestroModule::CheckServos(int msSinceLastCheck)
{
    if (xSemaphoreTake(this->stateMutex, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "CheckServos: state busy on module %d, skipping tick", this->idx);
        return;
    }

    uint32_t turnedOff = 0;
    uint32_t sendBusy = 0;
    uint32_t queueFull = 0;
    uint32_t noMemory = 0;

    // Channels a config reload left driven without tracking (T-010, T-015). Decided
    // and enqueued under stateMutex like the releases below, so a new command
    // can't re-arm a channel between the decision and its off; the pure step
    // keeps a bit until its off is queued and waits while loading.
    auto trySendOff = [this](int i)
    {
        if (xSemaphoreTake(this->mutex, 0) != pdTRUE)
        {
            return ReloadOffResult::SendBusy;
        }
        EnqueueResult result = this->setServoOff(i, 0);
        xSemaphoreGive(this->mutex);
        // Exhaustive (no default): a new EnqueueResult fails the -Werror=all build here.
        switch (result)
        {
        case EnqueueResult::Queued:
            return ReloadOffResult::Queued;
        case EnqueueResult::QueueFull:
            return ReloadOffResult::QueueFull;
        case EnqueueResult::NoMemory:
            return ReloadOffResult::NoMemory;
        }
        return ReloadOffResult::NoMemory;
    };
    ReloadReleaseOutcome reload = StepReloadRelease(pendingReloadRelease, channels, 24, this->loading, trySendOff);
    pendingReloadRelease = reload.pending;
    uint32_t reloadReleased = reload.released;
    sendBusy |= reload.sendBusy;
    queueFull |= reload.queueFull;
    noMemory |= reload.noMemory;

    for (size_t i = 0; i < 24; i++)
    {
        if (!channels[i].isServo || !channels[i].on)
        {
            continue;
        }

        int deadline = ServoReleaseDeadlineMs(channels[i].speed, channels[i].acceleration, channels[i].releaseMs);

        // Stop accumulating once due, so a wedged send path cannot overflow it.
        if (channels[i].currentPos < deadline)
        {
            channels[i].currentPos += msSinceLastCheck;
        }
        if (channels[i].currentPos < deadline)
        {
            continue;
        }

        if (xSemaphoreTake(this->mutex, 0) != pdTRUE)
        {
            sendBusy |= 1u << i;
            continue;
        }

        EnqueueResult result = this->setServoOff(i, 0);
        xSemaphoreGive(this->mutex);

        if (result == EnqueueResult::Queued)
        {
            channels[i].on = false;
            channels[i].currentPos = 0;
            turnedOff |= 1u << i;
        }
        else if (result == EnqueueResult::QueueFull)
        {
            queueFull |= 1u << i;
        }
        else
        {
            noMemory |= 1u << i;
        }
    }

    xSemaphoreGive(this->stateMutex);

    for (size_t i = 0; i < 24; i++)
    {
        if (turnedOff & (1u << i))
        {
            ESP_LOGI(TAG, "Turning off servo %d on module %d", i, this->idx);
        }
    }
    if (reloadReleased != 0)
    {
        ESP_LOGI(TAG, "CheckServos: module %d sent offs to channels 0x%06X left energized by a reload", this->idx,
                 (unsigned)reloadReleased);
    }
    if (sendBusy != 0)
    {
        ESP_LOGW(TAG, "CheckServos: send busy on module %d, channels 0x%06X retry next tick", this->idx,
                 (unsigned)sendBusy);
    }
    if (queueFull != 0)
    {
        ESP_LOGW(TAG, "CheckServos: serial queue full on module %d, channels 0x%06X retry next tick", this->idx,
                 (unsigned)queueFull);
    }
    if (noMemory != 0)
    {
        ESP_LOGE(TAG, "CheckServos: out of memory on module %d, channels 0x%06X retry next tick", this->idx,
                 (unsigned)noMemory);
    }
}

MaestroModule::SendStage MaestroModule::setServoPosition(uint8_t channel, int targetUs, int lastPosUs, int speed,
                                                         int acceleration)
{
    uint8_t cmd[4] = {};
    const TickType_t wait = pdMS_TO_TICKS(SEND_QUEUE_WAIT_MS);
    SendStage stage = SendStage::None;

    cmd[1] = channel;

    // Stop at the first dropped frame and report how far we got: a delivered
    // target after a dropped speed frame would move at the Maestro's previous
    // speed while the release deadline assumes the new one, so the caller
    // reconciles the tracked limits to the stage reached.

    // Re-energize the servo at its last commanded position before the
    // speed/accel frames. A released servo (target 0) has no position as far
    // as the Maestro is concerned and jumps straight to its next target, so
    // this frame must say "where you already are" for the limits to shape
    // the real move. Same µs units and encoding as the target frame (T-006:
    // it used to go out raw, a quarter of the intended pulse).
    if (lastPosUs != -1)
    {
        cmd[0] = SET_SERVO_COMMAND;
        EncodeMaestroTarget(lastPosUs, cmd[2], cmd[3]);

        // The Maestro needs time to act on this frame before the target replaces
        // it: sent back to back, about half of the moves from released jumped at
        // full speed (T-012 bench). The serial task holds the channel after it.
        if (this->enqueueFrame(cmd, 4, wait, SERIAL_MSG_BYTES_THEN_HOLD) != EnqueueResult::Queued)
        {
            return stage;
        }
        stage = SendStage::LastPos;
    }

    cmd[0] = SET_SERVO_SPEED_COMMAND;
    cmd[2] = speed & 0x7F;
    cmd[3] = (speed >> 7) & 0x7F;

    if (this->enqueueFrame(cmd, 4, wait) != EnqueueResult::Queued)
    {
        return stage;
    }
    stage = SendStage::Speed;

    cmd[0] = SET_SERVO_ACCELERATION_COMMAND;
    cmd[2] = acceleration & 0x7F;
    cmd[3] = (acceleration >> 7) & 0x7F;

    if (this->enqueueFrame(cmd, 4, wait) != EnqueueResult::Queued)
    {
        return stage;
    }
    stage = SendStage::Accel;

    cmd[0] = SET_SERVO_COMMAND;
    EncodeMaestroTarget(targetUs, cmd[2], cmd[3]);

    if (this->enqueueFrame(cmd, 4, wait) != EnqueueResult::Queued)
    {
        return stage;
    }

    ESP_LOGD(TAG, "command sent to channel: %d", channel);
    return SendStage::Target;
}

void MaestroModule::reconcileLimits(int channel, SendStage stage, int oldSpeed, int oldAccel)
{
    // Speed and accel both went out => the tracked limits already match the
    // wire, whatever happened to the target frame.
    if (static_cast<int>(stage) >= static_cast<int>(SendStage::Accel))
    {
        return;
    }

    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG, "reconcileLimits: state mutex timeout, deadline for channel %d on module %d may run short",
                 channel, this->idx);
        return;
    }

    if (static_cast<int>(stage) < static_cast<int>(SendStage::Speed))
    {
        channels[channel].speed = oldSpeed;
    }
    channels[channel].acceleration = oldAccel;

    xSemaphoreGive(this->stateMutex);
}

void MaestroModule::recordLastPos(int channel, int us)
{
    // The target frame went out, so the next move's pre-position frame
    // re-energizes the servo here. Caller holds `mutex`; takes stateMutex
    // briefly. On a timeout the previous value stands: the next move starts
    // with a jump to wherever that was, which is exactly the pre-T-006
    // behaviour, so WARN and move on.
    if (xSemaphoreTake(this->stateMutex, pdMS_TO_TICKS(STATE_MUTEX_WAIT_MS)) != pdTRUE)
    {
        ESP_LOGW(TAG,
                 "recordLastPos: state mutex timeout, next move for channel %d on module %d re-energizes at the "
                 "previous target",
                 channel, this->idx);
        return;
    }

    channels[channel].lastPos = us;

    xSemaphoreGive(this->stateMutex);
}

MaestroModule::EnqueueResult MaestroModule::setServoOff(uint8_t channel, TickType_t wait)
{
    uint8_t cmd[4] = {};

    cmd[0] = SET_SERVO_COMMAND;
    cmd[1] = channel;
    cmd[2] = 0x00;
    cmd[3] = 0x00;

    return this->enqueueFrame(cmd, 4, wait);
}

void MaestroModule::getError()
{
    uint8_t cmd[1] = {};

    cmd[0] = GET_ERROR_COMMAND;

    this->sendQueueMsg(cmd, 1);
}

bool MaestroModule::takeSendMutex()
{
    for (int attempt = 0; attempt < SEND_MUTEX_ATTEMPTS; attempt++)
    {
        if (xSemaphoreTake(this->mutex, pdMS_TO_TICKS(SEND_MUTEX_WAIT_MS)) == pdTRUE)
        {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(10)); // wait a bit before retrying
    }

    ESP_LOGE(TAG, "Send mutex timeout on module %d after %d attempts", this->idx, SEND_MUTEX_ATTEMPTS);
    return false;
}

MaestroModule::EnqueueResult MaestroModule::enqueueFrame(const uint8_t *cmd, size_t size, TickType_t wait,
                                                         int messageId)
{
    // Never logs: CheckServos calls this under stateMutex on the esp_timer
    // task. Callers report the result with channel/module identity, outside
    // any lock.
    queue_serial_msg_t msg;

    msg.message_id = messageId;
    msg.baudrate = this->baudRate;
    msg.data = (uint8_t *)malloc(size);
    if (msg.data == NULL)
    {
        return EnqueueResult::NoMemory;
    }
    memcpy(msg.data, cmd, size);
    msg.dataSize = size;

    if (xQueueSend(this->serialQueue, &msg, wait) != pdTRUE)
    {
        free(msg.data);
        return EnqueueResult::QueueFull;
    }

    return EnqueueResult::Queued;
}

void MaestroModule::sendQueueMsg(uint8_t cmd[], size_t size)
{
    if (!this->takeSendMutex())
    {
        ESP_LOGE(TAG, "sendQueueMsg: frame dropped on module %d", this->idx);
        return;
    }

    EnqueueResult result = this->enqueueFrame(cmd, size, pdMS_TO_TICKS(SEND_QUEUE_WAIT_MS));
    if (result != EnqueueResult::Queued)
    {
        ESP_LOGW(TAG, "sendQueueMsg: frame 0x%02X dropped on module %d (%s)", cmd[0], this->idx,
                 result == EnqueueResult::NoMemory ? "no memory" : "serial queue full");
    }

    xSemaphoreGive(this->mutex);
}
