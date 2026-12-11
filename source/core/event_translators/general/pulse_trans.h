#pragma once
#include "../event_change.h"
#include <chrono>

// Pulse (One-Shot) Event Translator
// Purpose: Emits a fixed-duration press and automatic release on button down,
//          ignoring how long the physical button is held.
// Usage:   event = pulse(trans, int duration_ms=50)
//          e.g. vkb-right.g__th1 = pulse(btn_trigger)
//               vkb-right.th1    = pulse(key(key_space), 40)

class pulse_trans : public event_translator {
public:
  event_translator* trans = nullptr;
  int duration_ms = 50;
  virtual_device* virt_keyboard = nullptr;

  mutable bool active = false;
  mutable std::chrono::steady_clock::time_point start_time;

  pulse_trans(event_translator* trans = nullptr, int duration_ms = 50, virtual_device* virt_kb = nullptr);
  virtual ~pulse_trans();

  virtual void process(struct mg_ev ev, virtual_device* out) override;
  virtual void process_recurring(virtual_device* out) const override;
  virtual void attach(input_source* source) override;
  virtual bool wants_recurring_events() override;

  virtual int get_out_button() const override;
  virtual virtual_device* get_target_device(virtual_device* default_out) const override;

  virtual pulse_trans* clone() override;

  static const char* decl;
  pulse_trans(std::vector<MGField>& fields);
  virtual void fill_def(MGTransDef& def) override;
};
