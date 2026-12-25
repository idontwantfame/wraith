// Host stand-in for the SDK's settings: one core, no task watchdog.
#pragma once
#define CONFIG_FREERTOS_UNICORE 1
#define CONFIG_ASYNC_TCP_USE_WDT 0
