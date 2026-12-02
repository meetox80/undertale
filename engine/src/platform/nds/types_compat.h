#pragma once

#include <sys/types.h>

#undef quad

#define PORT_HOT __attribute__((section(".itcm.text.hot"), noinline, target("arm")))
