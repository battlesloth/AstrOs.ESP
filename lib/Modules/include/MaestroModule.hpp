#ifndef MAESTROMODULE_HPP
#define MAESTROMODULE_HPP

#include <AstrOsStructs.h>
#include <atomic>
#include <esp_err.h>
#include <hal/uart_types.h>
#include <string>
// needed for QueueHandle_t, must be in this order
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

struct MaestroChannelSnapshot; // RandomSpanAdmission.hpp

#define BAUD_RATE_INDICATION 0xAA
#define SET_SERVO_COMMAND 0x84
#define SET_SERVO_SPEED_COMMAND 0x87
#define SET_SERVO_ACCELERATION_COMMAND 0x89
#define GET_SERVO_POSITION_COMMAND 0x90
#define ANY_SERVO_MOVING_STATE_COMMAND 0x93
#define SET_MULTIPLE_SERVOS_COMMAND 0x9F
#define GET_ERROR_COMMAND 0xA1
#define HOME_COMMAND 0xA2

// speed is (.25us/10ms) * n, where n is 0-255
// 0 is no speed limit
// An extended range servo is 500-2500us at 180 degrees
// therefore 11.111...us per degree
// ~(degree/second * .11111) / .25 = speed value
// Speed 1 is ~2.25 degrees/second
// Speed 255 is ~573 degree/second

// acceleration is (0.25us)/(10ms)/(80ms) * n, where n is 0-255
// 0 is no acceleration limit
// An extended range servo is 500-2500us at 180 degrees
// therefore 11.111...us per degree
// ~(degree/second^2 * 11.111) / 312.5 = acceleration value
// Acceleration 1 is ~28 degrees/second^2
// Acceleration 255 is ~7175 degree/second^2

class MaestroModule
{
private:
    // Result of enqueueFrame. It never logs -- CheckServos calls it under
    // stateMutex on the esp_timer task -- so the caller reports the reason.
    enum class EnqueueResult
    {
        Queued,
        QueueFull,
        NoMemory
    };
    // How far setServoPosition got. Frames go out in this order, and the
    // Maestro keeps whatever limit was in force for any frame that did not.
    enum class SendStage
    {
        None = 0,
        LastPos = 1,
        Speed = 2,
        Accel = 3,
        Target = 4
    };

    // True from the start of LoadConfig until homing is done. Atomic because
    // LoadConfig writes it outside stateMutex (a store there can't fail, unlike a
    // timed take) while CheckServos and SetServoPosition read it on other tasks.
    std::atomic<bool> loading{false};
    // Channels a config reload left driven without tracking: servos energized when
    // it reset their tracking (T-010), and outputs a command or the slider drove
    // that the new config makes disabled servos (T-015). Each
    // CheckServos tick (not while loading) sends an off, via StepReloadRelease, to
    // those that still need one (ChannelsToReleaseAfterReload), and clears a bit only
    // once its off is queued, so a failed enqueue retries instead of leaving the servo
    // powered. Guarded by stateMutex.
    uint32_t pendingReloadRelease = 0;
    // Disabled channels QueueCommand has warned about since the last config load
    // (MarkDisabledWarned, T-015): one warning per channel per config. Guarded by
    // stateMutex; LoadConfig clears it.
    uint32_t disabledWarned = 0;
    int idx;
    int baudRate;

    // Per-instance channel state (config + release tracking). `{}`-initialized
    // at construction (zeros, except releaseMs, which takes its 5 s default). LoadConfig() copies the parsed file over
    // entries 0..maxId as whole structs (release tracking there is reset, then HomeServos() re-arms it); entries above
    // the file's highest id -- and all entries if the file is missing or unparseable -- keep prior state on reload.
    // Both run on the boot / RELOAD_CONFIG path. Written by QueueCommand and SetServoPosition on task context and by
    // Panic() on interfaceResponseQueueTask (T-004); read-modify-written by CheckServos() on the esp_timer task.
    //
    // Locking (T-003): every access is under stateMutex. QueueCommand,
    // SetServoPosition and HomeServos each hold `mutex` (the send mutex) once
    // across their state update and all of their frames, taking stateMutex
    // briefly inside -- lock order send -> state, and stateMutex is never held
    // across a *blocking* enqueue. CheckServos runs on the esp_timer task and
    // uses only zero-wait takes and a zero-timeout enqueue (that one is under
    // stateMutex by design); the inverted order there cannot deadlock because
    // a try-take never waits. Panic is a command-path operation too, with two
    // differences: it clears tracking only after an off frame was queued, and
    // on a stateMutex timeout it still sends the offs (reading `enabled` and
    // `isServo` unlocked) rather than aborting. It touches servo channels
    // only -- panic is a stop, and a GPIO output "stops" by holding its state.
    servo_channel channels[24] = {};

    QueueHandle_t serialQueue;
    SemaphoreHandle_t mutex = nullptr;      // send mutex: one hold per operation (T-003)
    SemaphoreHandle_t stateMutex = nullptr; // guards channels[]
    void SendCommand(uint8_t *cmd);
    // Frame builders; the caller holds `mutex`. setServoPosition enqueues up
    // to four frames with a 500 ms wait each and stops at the first drop,
    // returning the last stage that went out (Target = complete); the caller
    // logs with identity and calls recordLastPos or reconcileLimits. Both
    // positions are in µs and share one encoder (EncodeMaestroTarget);
    // lastPosUs is the pre-position frame: -1 sends none, 0 sends an
    // explicit off first (HomeServos, for a servo; PlanHomeMove decides). setServoOff enqueues one frame with
    // `wait` and returns the result -- CheckServos calls it with stateMutex
    // held and wait 0; Panic with stateMutex released and 500 ms.
    SendStage setServoPosition(uint8_t channel, int targetUs, int lastPosUs, int speed, int acceleration);
    // After a complete send, remember the target so the next move's
    // pre-position frame re-energizes the servo where it is (T-006).
    // Caller holds `mutex`; takes stateMutex briefly.
    void recordLastPos(int channel, int us);
    // After a partial send, make the tracked speed/accel match what the
    // Maestro is actually using so the release deadline models the real
    // move: a frame that did not go out leaves the previous value in force.
    // Caller holds `mutex`; takes stateMutex briefly.
    void reconcileLimits(int channel, SendStage stage, int oldSpeed, int oldAccel);
    // Homes every enabled channel, and drives each channel set in `driveOff` (disabled
    // outputs the reload found driven, T-015) to its digital off level, deciding each
    // with PlanHomeMove. LoadConfig only: the mask comes from its PlanReload.
    void HomeServos(uint32_t driveOff);
    // Logs the disabled outputs a reload's drive-off didn't reach (T-015); no-op for 0.
    // `retried`: the next config sync will try them again.
    void logDriveOffLost(uint32_t lost, bool retried);
    EnqueueResult setServoOff(uint8_t channel, TickType_t wait);
    int getServoPosition(uint8_t channel);
    // Takes `mutex` itself via sendQueueMsg -- never call with `mutex` held.
    void getError();
    // Bounded take of `mutex`: a 100 ms take retried at most 20 times (~2.2 s),
    // then ESP_LOGE and false. The command paths return before touching any
    // channel state when this fails.
    bool takeSendMutex();
    // Takes no lock and never logs: mallocs a copy of cmd and xQueueSends it
    // with `wait`. Nothing is left allocated on failure. messageId is the
    // queue_serial_msg_t kind: bytes, or bytes then a hold (pre-position frames).
    EnqueueResult enqueueFrame(const uint8_t *cmd, size_t size, TickType_t wait, int messageId = SERIAL_MSG_BYTES);
    // Single-frame convenience: takeSendMutex -> enqueueFrame(500 ms) -> give.
    void sendQueueMsg(uint8_t cmd[], size_t size);

public:
    MaestroModule(QueueHandle_t queue, int idx, int baud);
    ~MaestroModule();

    // One instance per physical Maestro. A copy would fork the per-instance
    // channel state (channels) and share the FreeRTOS mutex handles.
    MaestroModule(const MaestroModule &) = delete;
    MaestroModule &operator=(const MaestroModule &) = delete;

    // false if a mutex could not be created (heap exhaustion). The constructor
    // cannot fail in this codebase (no exceptions), so the creator must check
    // this before keeping the instance -- every method assumes both handles.
    bool IsValid() const;

    void UpdateConfig(QueueHandle_t queue, int baud);
    void LoadConfig();
    void QueueCommand(uint8_t *cmd);
    void SetServoPosition(int channel, int ms);
    // A channel's config and last commanded target, copied under stateMutex
    // (the random-effects task, T-009). False when channel is out of range, or
    // when stateMutex is busy (a config reload holds it across the SD read;
    // logged here with the module's identity).
    bool GetChannelSnapshot(int channel, MaestroChannelSnapshot *out);
    void Panic();
    // periodically check servos to turn them off
    void CheckServos(int msSinceLastCheck);
};

#endif