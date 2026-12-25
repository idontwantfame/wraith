"""PlatformIO post-script for the host tests: link with the sanitizers too
(PlatformIO passes -fsanitize to the compiler only)."""

Import("env")  # noqa: F821 (injected by PlatformIO / SCons)

env.Append(LINKFLAGS=["-fsanitize=address,undefined"])  # noqa: F821
