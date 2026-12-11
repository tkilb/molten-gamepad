#include "pulse_trans.h"
#include "../event_translator_macros.h"

const char* pulse_trans::decl = "event = pulse(trans, int duration_ms=50)";

pulse_trans::pulse_trans(event_translator* trans, int duration_ms, virtual_device* virt_kb)
    : trans(trans ? trans->clone() : nullptr),
      duration_ms(duration_ms < 10 ? 10 : duration_ms),
      virt_keyboard(virt_kb) {
}

pulse_trans::~pulse_trans() {
  if (trans) {
    delete trans;
    trans = nullptr;
  }
}

int pulse_trans::get_out_button() const {
  return trans ? trans->get_out_button() : -1;
}

virtual_device* pulse_trans::get_target_device(virtual_device* default_out) const {
  if (trans) {
    virtual_device* dev = trans->get_target_device(default_out);
    if (dev && dev != default_out) {
      return dev;
    }
  }
  int code = get_out_button();
  if (code >= 0 && is_keyboard_key(code) && virt_keyboard) {
    return virt_keyboard;
  }
  return default_out;
}

void pulse_trans::process(struct mg_ev ev, virtual_device* out) {
  if (ev.value > 0) {
    virtual_device* target_dev = get_target_device(out);
    virtual_device* dest = target_dev ? target_dev : out;
    start_time = std::chrono::steady_clock::now();
    active = true;
    if (trans) {
      trans->process({1, ev.override_type, ev.override_code, ev.override_value}, dest);
    }
    flush(dest);
  }
  // ev.value == 0 (button release) is ignored; release is driven by duration_ms.
}

void pulse_trans::process_recurring(virtual_device* out) const {
  if (active) {
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start_time).count();
    if (elapsed >= duration_ms) {
      active = false;
      virtual_device* target_dev = get_target_device(out);
      virtual_device* dest = target_dev ? target_dev : out;
      if (trans) {
        trans->process({0, 0, 0, 0}, dest);
      }
      flush(dest);
    }
  }
}

void pulse_trans::attach(input_source* source) {
  if (trans) {
    trans->attach(source);
  }
}

bool pulse_trans::wants_recurring_events() {
  return true;
}

pulse_trans* pulse_trans::clone() {
  return new pulse_trans(this->trans, this->duration_ms, this->virt_keyboard);
}

pulse_trans::pulse_trans(std::vector<MGField>& fields) {
  BEGIN_READ_DEF;
  READ_TRANS(trans, MG_TRANS);
  READ_INT(duration_ms);
  if (duration_ms < 10) {
    duration_ms = 10;
  }
}

void pulse_trans::fill_def(MGTransDef& def) {
  BEGIN_FILL_DEF("pulse");
  FILL_DEF_TRANS(trans, MG_TRANS);
  FILL_DEF_INT(duration_ms);
}
