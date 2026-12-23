#pragma once

#include "core/emulator/emu_api.hpp"

namespace EmuBridge
{

void Attach(const orion::emu_api::Api* api);

const orion::emu_api::Api* Api();

}
