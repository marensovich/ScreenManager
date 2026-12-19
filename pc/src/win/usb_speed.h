// USB link mode of the tablet's port (ТЗ "Режим USB"): finds the USB device whose instance id ends with the adb
// serial, asks its parent hub for the connection information of that port.
#pragma once

#include <string>

#include "core/profile.h"

namespace td::win {

UsbMode usb_mode_for_serial(const std::string& serial);

}  // namespace td::win
