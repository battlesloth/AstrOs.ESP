# scripts/

Build-support scripts that run outside the normal C++ build.

## version_gen.py

Called automatically by PlatformIO before every build via `extra_scripts = pre:scripts/version_gen.py` in `platformio.ini`. Resolves the firmware version from `../VERSION` + git state and writes `../lib_native/AstrOsUtility/src/version_generated.hpp` (gitignored).

Can also be run standalone for debugging:

```
python3 scripts/version_gen.py
```

The resolution rules are in the docstring at the top of `scripts/version_gen.py`; the CI design behind them was removed in T-057 (`git log --diff-filter=D --oneline -- '*ci-pipeline-design*'` finds it).
