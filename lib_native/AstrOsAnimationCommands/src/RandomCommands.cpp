#include "RandomCommands.hpp"

#include <AstrOsEnums.h>
#include <BaseCommand.hpp>

#include <cctype>
#include <climits>
#include <cstdlib>
#include <vector>

// No std::stoi here: exceptions are disabled, so a bad field would abort.

namespace
{
    constexpr size_t MAESTRO_RANDOM_FIELDS = 14;
    constexpr size_t GPIO_RANDOM_FIELDS = 6;

    constexpr int MIN_GAP_MS = 20;
    constexpr int MIN_SERVO_GAP_MS = 100;
    constexpr int MAX_POSITION = 100;
    constexpr int MAX_MAESTRO_MOTION = 255;

    // § C says base-10 integers; accept only an optional '-' then digits. strtoll
    // alone would skip leading whitespace and take a '+'.
    bool ToInt(const std::string &field, int &out)
    {
        size_t firstDigit = (!field.empty() && field[0] == '-') ? 1 : 0;
        if (firstDigit >= field.size() || !std::isdigit(static_cast<unsigned char>(field[firstDigit])))
        {
            return false;
        }

        // strtoll, not strtol: long long is 64-bit on every target, so the int
        // bounds below reject an out-of-int field the same way on the ESP32 and on
        // the native test host (strtol's long is 32-bit on the ESP32). A value past
        // long long saturates to LLONG_MIN/LLONG_MAX, which the int bounds also
        // reject, so errno isn't needed.
        char *end = nullptr;
        long long value = std::strtoll(field.c_str(), &end, 10);
        static_assert(sizeof(value) > sizeof(int),
                      "the parse must be wider than int so the int bounds can reject overflow");

        // Compare against size(), not '\0': strtoll stops at an embedded NUL.
        if (end != field.c_str() + field.size() || value < INT_MIN || value > INT_MAX)
        {
            return false;
        }

        out = static_cast<int>(value);
        return true;
    }

    // Splits val and converts every field. The type field (index 0) is checked
    // first: a mismatch is FIELD_COUNT ("not this command") whatever the other
    // fields hold.
    RandomParseError ParseFields(const std::string &val, size_t count, int expectedType, std::vector<int> &out)
    {
        BaseCommand splitter;
        str_vec_t parts = splitter.SplitTemplate(val);

        if (parts.size() != count)
        {
            return RandomParseError::FIELD_COUNT;
        }

        out.assign(count, 0);
        if (!ToInt(parts[0], out[0]))
        {
            return RandomParseError::NOT_A_NUMBER;
        }
        if (out[0] != expectedType)
        {
            return RandomParseError::FIELD_COUNT;
        }

        for (size_t i = 1; i < count; i++)
        {
            if (!ToInt(parts[i], out[i]))
            {
                return RandomParseError::NOT_A_NUMBER;
            }
        }

        return RandomParseError::NONE;
    }

    bool GapsValid(int spanMs, int minGapMs, int maxGapMs)
    {
        return minGapMs >= MIN_GAP_MS && maxGapMs >= minGapMs && spanMs >= minGapMs;
    }

    // The all-spans rules for a type 6 command: shared by the parser and the
    // servo check, so the servo check stands on its own.
    bool MaestroTargetAndGapsValid(const RandomMaestroCommand &cmd)
    {
        return cmd.module >= 0 && cmd.channel >= 0 && GapsValid(cmd.spanMs, cmd.minGapMs, cmd.maxGapMs);
    }

    bool InMotionRange(int value)
    {
        return value >= 0 && value <= MAX_MAESTRO_MOTION;
    }

    RandomMaestroParseResult MaestroReject(RandomParseError error)
    {
        RandomMaestroParseResult result{error, {}};
        result.cmd.module = -1;
        result.cmd.channel = -1;
        return result;
    }

    RandomGpioParseResult GpioReject(RandomParseError error)
    {
        RandomGpioParseResult result{error, {}};
        result.cmd.channel = -1;
        return result;
    }
} // namespace

RandomMaestroParseResult ParseRandomMaestroCommand(const std::string &val)
{
    std::vector<int> f;
    RandomParseError error = ParseFields(val, MAESTRO_RANDOM_FIELDS, MODULE_TYPE::MAESTRO_RANDOM, f);
    if (error != RandomParseError::NONE)
    {
        return MaestroReject(error);
    }

    // f[0] is the type and f[1] the delta: both must be ints, but the delta isn't
    // stored (the dispatch loop already used it).
    RandomMaestroCommand cmd{};
    cmd.module = f[2];
    cmd.channel = f[3];
    cmd.spanMs = f[4];
    cmd.minGapMs = f[5];
    cmd.maxGapMs = f[6];
    cmd.minPos = f[7];
    cmd.maxPos = f[8];
    cmd.minMove = f[9];
    cmd.maxMove = f[10];
    cmd.minSpeed = f[11];
    cmd.maxSpeed = f[12];
    cmd.acceleration = f[13];

    if (!MaestroTargetAndGapsValid(cmd))
    {
        return MaestroReject(RandomParseError::OUT_OF_RANGE);
    }

    return {RandomParseError::NONE, cmd};
}

RandomGpioParseResult ParseRandomGpioCommand(const std::string &val)
{
    std::vector<int> f;
    RandomParseError error = ParseFields(val, GPIO_RANDOM_FIELDS, MODULE_TYPE::GPIO_RANDOM, f);
    if (error != RandomParseError::NONE)
    {
        return GpioReject(error);
    }

    // f[0] is the type and f[1] the delta (see ParseRandomMaestroCommand).
    RandomGpioCommand cmd{};
    cmd.channel = f[2];
    cmd.spanMs = f[3];
    cmd.minGapMs = f[4];
    cmd.maxGapMs = f[5];

    if (cmd.channel < 0 || !GapsValid(cmd.spanMs, cmd.minGapMs, cmd.maxGapMs))
    {
        return GpioReject(RandomParseError::OUT_OF_RANGE);
    }

    return {RandomParseError::NONE, cmd};
}

bool RandomServoFieldsValid(const RandomMaestroCommand &cmd)
{
    if (!MaestroTargetAndGapsValid(cmd))
    {
        return false;
    }

    // Position bounds first, so the range arithmetic below cannot overflow.
    if (cmd.minPos < 0 || cmd.maxPos > MAX_POSITION || cmd.minPos >= cmd.maxPos)
    {
        return false;
    }

    int range = cmd.maxPos - cmd.minPos;

    // Up to the whole range: where neither direction has room, the move goes to the
    // farther limit (NextServoTarget).
    bool moveValid = cmd.minMove >= 1 && cmd.minMove <= range &&
                     (cmd.maxMove == 0 || (cmd.maxMove >= cmd.minMove && cmd.maxMove <= range));

    // 0 (unlimited) only as a pair: a range from 0 would mix "unlimited" into it.
    bool speedValid = (cmd.minSpeed == 0 && cmd.maxSpeed == 0) ||
                      (cmd.minSpeed >= 1 && cmd.minSpeed <= cmd.maxSpeed && cmd.maxSpeed <= MAX_MAESTRO_MOTION);

    return moveValid && speedValid && cmd.minGapMs >= MIN_SERVO_GAP_MS && InMotionRange(cmd.acceleration);
}

const char *RandomParseErrorName(RandomParseError error)
{
    // No default, so -Wswitch flags a new enumerator that has no name yet.
    switch (error)
    {
    case RandomParseError::NONE:
        return "NONE";
    case RandomParseError::FIELD_COUNT:
        return "FIELD_COUNT";
    case RandomParseError::NOT_A_NUMBER:
        return "NOT_A_NUMBER";
    case RandomParseError::OUT_OF_RANGE:
        return "OUT_OF_RANGE";
    }
    return "UNKNOWN";
}
