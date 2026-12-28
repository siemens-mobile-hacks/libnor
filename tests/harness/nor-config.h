#pragma once

#define __nor_xip		__attribute__((section(".ramtext.nor")))
#define __nor_xip_data	__attribute__((section(".ramtext.nor_const")))
