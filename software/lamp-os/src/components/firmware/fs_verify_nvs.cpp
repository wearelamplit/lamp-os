#include <nvs.h>

#include "components/firmware/fs_verify.hpp"

namespace lamp { namespace firmware {

namespace {
constexpr const char* kNamespace = "fs_ota";
constexpr const char* kKey = "unverified";

using State = FsUnverifiedFlag::State;

State readStored() {
  nvs_handle_t h;
  esp_err_t err = nvs_open(kNamespace, NVS_READONLY, &h);
  if (err == ESP_ERR_NVS_NOT_FOUND) return State::Clear;
  if (err != ESP_OK) return State::Unreadable;
  uint8_t v = 0;
  err = nvs_get_u8(h, kKey, &v);
  nvs_close(h);
  if (err == ESP_ERR_NVS_NOT_FOUND) return State::Clear;
  if (err != ESP_OK) return State::Unreadable;
  return v != 0 ? State::Set : State::Clear;
}
}  // namespace

State NvsFsUnverifiedFlag::state() {
  if (!loaded_) {
    state_ = readStored();
    loaded_ = true;
  }
  return state_;
}

bool NvsFsUnverifiedFlag::store(uint8_t v) {
  nvs_handle_t h;
  if (nvs_open(kNamespace, NVS_READWRITE, &h) != ESP_OK) return false;
  const bool ok = nvs_set_u8(h, kKey, v) == ESP_OK && nvs_commit(h) == ESP_OK;
  nvs_close(h);
  if (ok) {
    state_ = v != 0 ? State::Set : State::Clear;
    loaded_ = true;
  }
  return ok;
}

}}  // namespace lamp::firmware
