#pragma once

#include "emu_api.hpp"

namespace emu_control {

const orion::emu_api::Api* api();

bool attach(void* module);

}
