#pragma once

#include <optional>

#include "dashboard/dashboard.h"
#include "forecast_face.h"
#include "landscape_face.h"
#include "esphome/components/display/display.h"
#include "esphome/components/font/font.h"
#include "esphome/components/time/real_time_clock.h"
#include "weather_face.h"
#include "weather_model.h"

namespace esphome::pixoo64::dashboard {

using weather::WeatherFace;
using weather::WeatherFonts;

// Weather dashboard. It gathers values from the WeatherSource port plus the
// clock (the WeatherModel), builds an immutable view, and hands that to one
// face, which owns the drawing. The face is bound per dashboard instance at
// composition time, so each face is its own selectable dashboard.
class WeatherDashboard : public Dashboard {
 public:
  void set_font_small(font::Font *f) { this->fonts_.small = f; }
  void set_font_big(font::Font *f) { this->fonts_.big = f; }
  void set_time(time::RealTimeClock *t) { this->weather_.set_time(t); }
  void set_fixed_time(time_t epoch) { this->weather_.set_fixed_time(epoch); }
  void set_source(pixoo::WeatherSource *source) {
    this->weather_.set_source(source);
  }
  void set_face(WeatherFace *face) { this->face_ = face; }

  void CaptureInputs() override { this->weather_.CaptureTime(); }

  bool available() const override {
    return this->fonts_.small != nullptr && this->fonts_.big != nullptr &&
           this->face_ != nullptr;
  }

  void Prepare(uint32_t now_ms) override {
    (void) now_ms;
    this->weather_.RequestRefresh();
  }

  PreparationState GetPreparationState() const override {
    if (!this->available() || !this->weather_.has_source())
      return PreparationState::kUnavailable;
    return this->weather_.available() ? PreparationState::kReady
                                      : PreparationState::kPreparing;
  }

  PreparationState PrepareToShow(uint32_t) override {
    if (!this->available() || !this->weather_.has_source())
      return PreparationState::kUnavailable;
    this->weather_.BuildView(this->view_);
    this->first_frame_prepared_ = this->view_.has_value();
    return this->first_frame_prepared_ ? PreparationState::kReady
                                       : PreparationState::kPreparing;
  }

  bool HasPresentation() const override { return this->view_.has_value(); }

  void OnShow(uint32_t now_ms) override {
    if (this->face_ != nullptr)
      this->face_->OnShow(now_ms);
  }

  void OnHide(uint32_t) override {
    this->first_frame_prepared_ = false;
    this->view_.reset();
  }

  void Tick(uint32_t now_ms) override {
    this->weather_.RequestRefresh();
    if (!this->first_frame_prepared_)
      this->weather_.BuildView(this->view_);
    this->first_frame_prepared_ = false;
    if (this->face_ != nullptr && this->view_ && this->view_->notice == pixoo::WeatherNotice::kNone)
      this->face_->Tick(*this->view_, now_ms);
  }

  void Render(display::Display &display) const override {
    if (!this->view_ || this->face_ == nullptr)
      return;
    if (this->view_->notice != pixoo::WeatherNotice::kNone) {
      display.fill(Color(0, 0, 0));
      display.print(32, 18, this->fonts_.big, Color(255, 184, 62), display::TextAlign::TOP_CENTER,
                    this->view_->notice == pixoo::WeatherNotice::kSetEntity ? "SET" : "NO DATA");
      display.print(32, 38, this->fonts_.small, Color(235, 238, 245), display::TextAlign::TOP_CENTER,
                    "WEATHER ENTITY");
      return;
    }
    this->face_->Render(display, *this->view_, this->fonts_);
  }

 protected:
  WeatherFonts fonts_;
  ::esphome::pixoo64::weather::WeatherModel weather_;
  WeatherFace *face_{nullptr};
  std::optional<weather::WeatherViewModel> view_;
  bool first_frame_prepared_{false};
};

class ForecastWeatherDashboard : public WeatherDashboard {
 public:
  ForecastWeatherDashboard() { this->set_face(&this->face_impl_); }

 protected:
  weather::ForecastFace face_impl_;
};

class LandscapeWeatherDashboard : public WeatherDashboard {
 public:
  LandscapeWeatherDashboard() { this->set_face(&this->face_impl_); }

 protected:
  weather::LandscapeFace face_impl_;
};

}  // namespace esphome::pixoo64::dashboard
