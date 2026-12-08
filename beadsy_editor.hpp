#pragma once

#if !defined(PULP_HEADLESS)

#include "beadsy_editor_api.hpp"
#if defined(BEADSY_VELLUM_EDITOR)
#include <pulp/vellum/editor_env.hpp>
#include <vellum/view/plugin_view_host.hpp>
#if defined(BEADSY_UI_PROOF)
#include "beadsy_ui_proof.hpp"
#endif
#endif
#include "beadsy.hpp"
#include "beadsy_panel_svg.hpp"
#if __has_include("beadsy_panel_png.hpp")
#include "beadsy_panel_png.hpp"
#define BEADSY_HAS_PANEL_PNG 1
#endif

#include <pulp/runtime/log.hpp>
#include <cassert>
#include <cstdlib>
#include <chrono>
#if defined(BEADSY_VELLUM_EDITOR)
#include <pthread.h>
#endif
#include <filesystem>
#include "beadsy_modulation_menu.hpp"
#if defined(BEADSY_LAB_VARIANT)
#include "beadsy_help.hpp"
#endif
#if __has_include(<pulp/host/audio_route_catalog.hpp>)
#include <pulp/host/audio_route_catalog.hpp>
#define BEADSY_HAS_AUDIO_ROUTE_CATALOG 1
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace beadsy {

namespace detail {
/// Host diagnostics switch: the file ~/.config/pulp/beadsy-diag turns on
/// low-rate os_log lines (prefix "[beadsy-diag]") that are readable from the
/// unified log even when a DAW hosts the AU out-of-process. Off by default.
inline bool host_diagnostics_enabled() {
  static const bool enabled = [] {
    const char *home = std::getenv("HOME");
    return home && std::filesystem::exists(std::string(home) + "/.config/pulp/beadsy-diag");
  }();
  return enabled;
}
} // namespace detail

namespace detail {

inline editor_view::View *root_view(editor_view::View *view) {
  if (!view)
    return nullptr;
  while (view->parent())
    view = view->parent();
  return view;
}

inline editor_view::Point local_to_root(editor_view::View *view,
                                       editor_view::Point point) {
  for (auto *current = view; current; current = current->parent()) {
    const auto bounds = current->bounds();
    point.x += bounds.x;
    point.y += bounds.y;
  }
  return point;
}

class PanelKnob final : public editor_view::Knob {
public:
  // The converted panel artwork is consistently about 1.8 pt left of the
  // DXF-to-view affine fit. Keep that calibration in the editor layout rather
  // than nudging individual controls and losing the relationship between the
  // source map and the native hit regions.
  // Utility controls are overlaid on the authored color strips.  The former
  // 0.64 mm global correction put their black caps visibly left of those
  // strips at Logic's reference scale; keep the shared affine fit nearly
  // neutral and let the source coordinates provide the alignment.
  static constexpr float kSourceXCorrectionMm = 0.10f;
  static constexpr float kSourceYCorrectionMm = 0.24f;
  static constexpr float kUtilityPaintRadiusFraction = 0.50f;

  static constexpr float kCapRadiusFraction = 0.62f;
  static constexpr float kOuterRadiusFraction = 1.14f;
  static constexpr float kPointerInnerHalfWidthFraction = 0.10f;
  static constexpr float kPointerOuterHalfWidthFraction = 0.055f;

  static float paint_radius_for_bounds(float width, float height) {
    // The layout width is the DXF-mapped knob diameter. Leave a small
    // margin for the shadow and modulation arc while keeping the ring at
    // the mapped physical diameter.
    return std::min(width, height * 0.78f) * 0.43f;
  }

  static float utility_paint_radius_for_bounds(float width, float height) {
    // Utility caps cover the source panel's outlined footprint.  Their view
    // bounds remain a little taller so the colored strip and printed icon can
    // continue below the cap without changing the hit target.
    return std::min(width, height * 0.78f) *
           kUtilityPaintRadiusFraction;
  }

  // Utility pots are identified in source panel units, rather than by their
  // rendered pixel radius.  That keeps the black-cap treatment stable when
  // the editor is resized or captured at a different scale.
  static constexpr bool is_utility_diameter(float diameter) {
    return diameter <= 6.0f;
  }

  PanelKnob(std::string caption, float diameter)
      : caption_(std::move(caption)), diameter_(diameter) {
    set_show_label(false);
    set_render_style(editor_view::WidgetRenderStyle::standard);
    set_id("beadsy-" + caption_);
  }

  void set_modulation_indicator(std::function<bool()> active) {
    modulation_active_ = std::move(active);
  }
  void set_modulation_phase(std::function<float()> phase) {
    modulation_phase_ = std::move(phase);
  }
  void set_accent(std::optional<editor_canvas::Color> accent) {
    accent_ = accent;
  }

  // Some AUv2 hosts deliver the secondary click to the embedded control but
  // do not run Pulp's root context dispatcher. Handle that case at the knob
  // boundary while preserving the normal Knob gesture path for left clicks.
  void on_mouse_event(const editor_view::MouseEvent &event) override {
    if (event.button == editor_view::MouseButton::right && event.isPress()) {
      if (on_context_menu)
        on_context_menu(event.position);
      return;
    }
    editor_view::Knob::on_mouse_event(event);
  }

  void paint(editor_canvas::Canvas &canvas) override {
    const auto b = local_bounds();
    const float cx = b.width * 0.5f;
    const bool utility_knob = is_utility_diameter(diameter_);
    // Utility pots sit at the top of a longer painted PCB strip. Keep their
    // cap anchored to the mapped diameter while allowing the strip to extend
    // below it; using the tall bounds' centre here made the strip peek above
    // the black cap at fractional editor scales.
    const float cy = utility_knob ? b.width * 0.5f : b.height * 0.43f;
    const float radius = utility_knob
                             ? utility_paint_radius_for_bounds(b.width, b.height)
                             : paint_radius_for_bounds(b.width, b.height);
    const float angle =
        editor_view::Knob::start_angle +
        (editor_view::Knob::end_angle - editor_view::Knob::start_angle) *
            modulated_display_value();
    // `radius` is in rendered pixels and therefore changes with editor scale.
    // The source-mapped diameter is the stable distinction between the seven
    // utility pots and the four larger Beads controls.

    // Auxiliary controls use a colored side strip only when the control is a
    // full-size indicator. The seven small utility pots in the reference are
    // entirely black with a single white pointer; allowing an accent behind
    // those caps makes color bleed above or beside the hardware silhouette.
    if (accent_ && !utility_knob) {
      canvas.set_fill_color(*accent_);
      const float top = cy + radius * 0.28f;
      const float bottom = b.height - radius * 0.18f;
      canvas.fill_rounded_rect(cx - radius * 0.66f, top, radius * 1.32f,
                               std::max(1.0f, bottom - top), radius * 0.58f);
    }

    // The seven utility controls are plain black pots with a white pointer.
    // They do not inherit the large Beads pot's pale cap, grooves, or halo.
    if (utility_knob) {
      canvas.set_fill_color(editor_canvas::Color::rgba8(14, 14, 14));
      canvas.fill_circle(cx, cy, radius * 1.04f);
      const float ux = std::cos(angle);
      const float uy = std::sin(angle);
      const float px = -uy;
      const float py = ux;
      const float inner = radius * 0.26f;
      const float outer = radius * 0.89f;
      const float half_width = radius * 0.13f;
      const editor_canvas::Canvas::Point2D pointer[] = {
          {cx + ux * inner + px * half_width, cy + uy * inner + py * half_width},
          {cx + ux * inner - px * half_width, cy + uy * inner - py * half_width},
          {cx + ux * outer - px * half_width, cy + uy * outer - py * half_width},
          {cx + ux * outer + px * half_width, cy + uy * outer + py * half_width},
      };
      canvas.set_fill_color(editor_canvas::Color::rgba8(242, 240, 227));
      canvas.fill_path(pointer, 4);
      return;
    }

    // The straight-on reference shows a black, physically segmented
    // annulus around a pale inset cap.  Keep this entirely procedural:
    // the reference photo is provenance only and is never embedded.
    const float outer_radius = radius * kOuterRadiusFraction;
    canvas.set_fill_color(editor_canvas::Color::rgba8(11, 11, 11));
    canvas.fill_circle(cx, cy, outer_radius);
    canvas.set_fill_color(editor_canvas::Color::rgba8(24, 24, 24));
    canvas.fill_circle(cx - radius * 0.04f, cy - radius * 0.05f,
                       radius * 1.01f);

    // Recessed radial grooves break up the annulus without relying on
    // image assets. Their spacing is stable at every control size.
    canvas.set_stroke_color(editor_canvas::Color::rgba8(8, 8, 8));
    canvas.set_line_cap(editor_canvas::LineCap::butt);
    canvas.set_line_width(std::max(1.0f, radius * 0.045f));
    constexpr int kGrooveCount = 28;
    constexpr float kTwoPi = 6.28318530717958647692f;
    for (int i = 0; i < kGrooveCount; ++i) {
      const float groove_angle =
          static_cast<float>(i) * kTwoPi / static_cast<float>(kGrooveCount);
      canvas.stroke_line(cx + radius * 0.70f * std::cos(groove_angle),
                         cy + radius * 0.70f * std::sin(groove_angle),
                         cx + radius * 0.99f * std::cos(groove_angle),
                         cy + radius * 0.99f * std::sin(groove_angle));
    }

    // The measured reference cap occupies approximately 53–61% of the
    // outer diameter.  A 0.62-radius inset lands at the middle of that
    // range after the outer shadow is included.
    canvas.set_fill_color(editor_canvas::Color::rgba8(232, 230, 218));
    canvas.fill_circle(cx - radius * 0.055f, cy - radius * 0.07f,
                       radius * kCapRadiusFraction);

    // Broad trapezoid pointer: the reference is a white slot rather than
    // the prior 6 px hairline.  It remains centered on the existing Knob
    // value angle, preserving automation and gesture semantics.
    const float ux = std::cos(angle);
    const float uy = std::sin(angle);
    const float px = -uy;
    const float py = ux;
    const float inner = radius * 0.42f;
    const float outer = radius * 0.97f;
    const float inner_half_width = radius * kPointerInnerHalfWidthFraction;
    const float outer_half_width = radius * kPointerOuterHalfWidthFraction;
    const editor_canvas::Canvas::Point2D pointer[] = {
        {cx + ux * inner + px * inner_half_width,
         cy + uy * inner + py * inner_half_width},
        {cx + ux * inner - px * inner_half_width,
         cy + uy * inner - py * inner_half_width},
        {cx + ux * outer - px * outer_half_width,
         cy + uy * outer - py * outer_half_width},
        {cx + ux * outer + px * outer_half_width,
         cy + uy * outer + py * outer_half_width},
    };
    canvas.set_fill_color(editor_canvas::Color::rgba8(244, 242, 230));
    canvas.fill_path(pointer, 4);

    // Modulation remains visible through the animated value/pointer. Do not
    // draw a second rotating Saturn-style ring around the knob: it reads as
    // an additional control and obscures the authored hardware silhouette.
  }

private:
  std::string caption_;
  float diameter_ = 0.0f;
  std::optional<editor_canvas::Color> accent_;
  std::function<bool()> modulation_active_;
  std::function<float()> modulation_phase_;
};

} // namespace detail

/// The hardware SEED control is a momentary button with a latch: grains play
/// while it is held, a four-second hold (or FREEZE pressed while it is held)
/// latches continuous generation, and a short press unlatches. The control
/// reports press and release with the held time; the editor turns those into
/// the three-state Seed Mode parameter. Keeping this as a native view makes
/// automation/state changes repaint the LED as well as the button.
class SeedModeControl final : public editor_view::View {
public:
  /// A press shorter than this is a tap and toggles the latch; a longer hold
  /// plays grains while held and restores the latch state on release.
  static constexpr double kTapSeconds = 0.35;

  SeedModeControl() {
    set_id("beadsy-seed-mode");
    set_access_role(editor_view::View::AccessRole::button);
    set_access_label("Seed Mode");
    set_focusable(true);
  }

  void set_mode(int mode) {
    // Seed Mode is a product control with three states (OFF, ON, LOCKED).
    // It is independent of the host audio-bus topology: AU-no-input and LV2
    // variants still expose the same seed-button semantics.
    mode_ = std::clamp(mode, 0, 2);
    const char *state = mode_ == 0 ? "off" : mode_ == 1 ? "on" : "locked";
    set_access_label(std::string("Seed Mode (") + state +
                     "); tap to latch or unlatch, hold for a burst");
    request_repaint();
  }
  int mode() const { return mode_; }
  void set_display_value_provider(std::function<float()> provider) {
    display_value_ = std::move(provider);
  }
  int displayed_mode() const {
    return display_value_ ? std::clamp(static_cast<int>(std::lround(display_value_())), 0, 2)
                          : mode_;
  }

  void set_on_press(std::function<void()> callback) {
    on_press_ = std::move(callback);
  }
  /// Called on release with the time the button was held, in seconds.
  void set_on_release(std::function<void(double)> callback) {
    on_release_ = std::move(callback);
  }
  void set_on_context_menu(std::function<void(editor_view::Point)> callback) {
    on_context_menu_ = std::move(callback);
  }
  /// Tests inject a clock so a four-second hold needs no four seconds.
  void set_clock(std::function<double()> seconds) { clock_ = std::move(seconds); }
  bool held() const { return held_; }
  /// Seconds the button has been held so far; 0 when it is up.
  double held_seconds() const { return held_ ? now() - press_time_ : 0.0; }

  void paint(editor_canvas::Canvas &canvas) override {
    // The editor compositor paints the full-size toggle face. Keep this
    // native view interactive for clicks and context menus, but do not paint
    // a second small circle over the face.
    (void)canvas;
  }

  void on_mouse_event(const editor_view::MouseEvent &event) override {
    if (event.button == editor_view::MouseButton::right && event.isPress()) {
      if (on_context_menu_)
        on_context_menu_(event.position);
      return;
    }
    // A left press is delivered once more on the legacy `on_mouse_down`
    // channel by every Pulp host; handling it here as well fired each toggle
    // twice per click (Freeze cancelled itself, the cyclers skipped a state).
  }
  void on_mouse_down(editor_view::Point) override {
    held_ = true;
    press_time_ = now();
    if (on_press_)
      on_press_();
  }
  void on_mouse_up(editor_view::Point) override {
    if (!held_)
      return;
    held_ = false;
    if (on_release_)
      on_release_(now() - press_time_);
  }
  bool wants_mouse_input() const override { return true; }

private:
  double now() const {
    if (clock_)
      return clock_();
    return std::chrono::duration<double>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }
  int mode_ = 0;
  bool held_ = false;
  double press_time_ = 0.0;
  std::function<double()> clock_;
  std::function<float()> display_value_;
  std::function<void()> on_press_;
  std::function<void(double)> on_release_;
  std::function<void(editor_view::Point)> on_context_menu_;
};

/// A native, source-backed FREEZE button.  The physical panel uses a large
/// top button; keeping this control procedural preserves the same silhouette
/// at every editor scale while the StateStore remains the automation
/// authority.
class FreezeControl final : public editor_view::View {
public:
  FreezeControl() {
    set_id("beadsy-freeze");
    set_access_role(editor_view::View::AccessRole::button);
    set_access_label("Freeze (off); click to toggle");
    set_focusable(true);
  }

  void set_pressed(bool pressed) {
    pressed_ = pressed;
    set_access_label(std::string("Freeze (") + (pressed ? "on" : "off") +
                     "); click to toggle");
    request_repaint();
  }
  bool pressed() const { return pressed_; }
  void set_display_value_provider(std::function<float()> provider) {
    display_value_ = std::move(provider);
  }
  bool displayed_pressed() const {
    return display_value_ ? display_value_() >= 0.5f : pressed_;
  }

  void set_on_press(std::function<void()> callback) {
    on_press_ = std::move(callback);
  }
  void set_on_context_menu(std::function<void(editor_view::Point)> callback) {
    on_context_menu_ = std::move(callback);
  }

  void paint(editor_canvas::Canvas &canvas) override {
    // The editor compositor paints the full-size toggle face. This native
    // view remains the hit target and context-menu owner only.
    (void)canvas;
  }

  void on_mouse_event(const editor_view::MouseEvent &event) override {
    if (event.button == editor_view::MouseButton::right && event.isPress()) {
      if (on_context_menu_)
        on_context_menu_(event.position);
      return;
    }
    // A left press is delivered once more on the legacy `on_mouse_down`
    // channel by every Pulp host; handling it here as well fired each toggle
    // twice per click (Freeze cancelled itself, the cyclers skipped a state).
  }
  void on_mouse_down(editor_view::Point) override {
    if (on_press_)
      on_press_();
  }
  bool wants_mouse_input() const override { return true; }

private:
  bool pressed_ = false;
  std::function<float()> display_value_;
  std::function<void()> on_press_;
  std::function<void(editor_view::Point)> on_context_menu_;
};

/// The physical lower-left control is a momentary black push button, not a
/// seventh miniature pot. Keep it separate from PanelKnob so it has no
/// parameter pointer, grooves, pale cap, or automation gesture.
class PushButtonControl final : public editor_view::View {
public:
  PushButtonControl() {
    set_id("beadsy-push-button");
    set_access_role(editor_view::View::AccessRole::button);
    set_access_label("Quality: 16-bit; click to cycle");
    set_focusable(true);
    set_cursor(editor_view::View::CursorStyle::pointer);
  }
  void set_quality(int quality) {
    quality_ = std::clamp(quality, 0, 3);
    static constexpr const char *names[] = {"4-bit", "12-bit", "7-bit", "16-bit"};
    set_access_label(std::string("Quality: ") + names[quality_] +
                     "; click to cycle");
    request_repaint();
  }
  int quality() const { return quality_; }
  void set_display_value_provider(std::function<float()> provider) {
    display_value_ = std::move(provider);
  }
  int displayed_quality() const {
    return display_value_ ? std::clamp(static_cast<int>(std::lround(display_value_())), 0, 3)
                          : quality_;
  }
  void set_on_press(std::function<void()> callback) {
    on_press_ = std::move(callback);
  }
  void set_on_context_menu(std::function<void(editor_view::Point)> callback) {
    on_context_menu_ = std::move(callback);
  }
  void paint(editor_canvas::Canvas &canvas) override {
    (void)canvas; // parent compositor paints the single full-size face
  }
  void on_mouse_event(const editor_view::MouseEvent &event) override {
    if (event.button == editor_view::MouseButton::right && event.isPress()) {
      if (on_context_menu_)
        on_context_menu_(event.position);
      return;
    }
    // A left press is delivered once more on the legacy `on_mouse_down`
    // channel by every Pulp host; handling it here as well fired each toggle
    // twice per click (Freeze cancelled itself, the cyclers skipped a state).
  }
  void on_mouse_down(editor_view::Point) override {
    if (on_press_)
      on_press_();
  }
  bool wants_mouse_input() const override { return true; }

private:
  int quality_ = 3;
  std::function<float()> display_value_;
  std::function<void()> on_press_;
  std::function<void(editor_view::Point)> on_context_menu_;
};

/// The reclaimed lower-left M control selects the assignable modulation
/// destination. It remains a real button even though the physical CV jack is
/// absent in software; the state is exposed for automation/UI feedback while
/// the DSP mapping remains deliberately product-local.
class AssignButtonControl final : public editor_view::View {
public:
  AssignButtonControl() {
    set_id("beadsy-assign-button");
    set_access_role(editor_view::View::AccessRole::button);
    set_access_label("CV Assign (Feedback); click to cycle");
    set_focusable(true);
    set_cursor(editor_view::View::CursorStyle::pointer);
  }
  int destination() const { return destination_; }
  void set_on_context_menu(std::function<void(editor_view::Point)> callback) {
    on_context_menu_ = std::move(callback);
  }
  void on_mouse_event(const editor_view::MouseEvent &event) override {
    if (event.button == editor_view::MouseButton::right && event.isPress()) {
      if (on_context_menu_)
        on_context_menu_(event.position);
      return;
    }
    // Left presses arrive on the legacy `on_mouse_down` channel below.
  }
  void on_mouse_down(editor_view::Point) override {
    destination_ = (destination_ + 1) % 3;
    static constexpr const char *names[] = {"Feedback", "Dry/Wet", "Reverb"};
    set_access_label(std::string("CV Assign (") + names[destination_] +
                     "); click to cycle");
    request_repaint();
  }
  bool wants_mouse_input() const override { return true; }
  void paint(editor_canvas::Canvas &canvas) override {
    (void)canvas; // parent compositor paints the single full-size face
  }
private:
  int destination_ = 0;
  std::function<void(editor_view::Point)> on_context_menu_;
};

/// Covers the legacy panel LED beside the quality station. Quality is exposed
/// by the single native circular button; leaving the artwork LED visible
/// would create a second, ambiguous state indicator.
class CenterIndicators final : public editor_view::View {
public:
  static constexpr float kLedXFraction = 0.23f;
  static constexpr float kButtonXFraction = 0.77f;
  static constexpr float kLedRadiusMm = 1.60f;
  static constexpr float kButtonRadiusMm = 3.72f;

  CenterIndicators() {
    set_id("beadsy-center-indicators");
    set_pointer_events(editor_view::View::PointerEvents::none);
    set_access_role(editor_view::View::AccessRole::image);
    set_access_label("Status indicators");
  }
  void set_quality(int quality) {
    quality_ = std::clamp(quality, 0, 3);
    request_repaint();
  }
  void paint(editor_canvas::Canvas &canvas) override {
    const auto b = local_bounds();
    const float unit = b.width / 12.0f;
    // The reviewed panel artwork contains a small red LED at the left side
    // of this station. Paint over that authored marker with exactly the
    // faceplate substrate the editor paints beneath the artwork; any other
    // tone reads as a pale disc beside the quality button.
    canvas.set_fill_color(editor_canvas::Color::rgba8(248, 248, 246));
    canvas.fill_circle(b.width * 0.23f, b.height * 0.5f,
                      std::max(2.0f, 2.25f * unit));
  }
  bool wants_mouse_input() const override { return false; }
private:
  int quality_ = 3;
};

/// Selects the software source path. Hardware Beads uses physical input
/// jacks; the plugin exposes the same choice explicitly for a stereo Main In
/// bus while retaining the internal wavetable fallback.
class ModeControl final : public editor_view::ComboBox {
public:
  ModeControl() {
    set_id("beadsy-source-mode");
    std::vector<std::string> modes{"MIDI Synth"};
    if (kAvailableSourceModeMax >= 1)
      modes.emplace_back("Main In");
    if (kAvailableSourceModeMax >= 2)
      modes.emplace_back("Sidechain");
    set_items(std::move(modes));
    set_selected_silent(0);
    set_access_label("Source: Synth (MIDI)");
    on_change = [this](int index) {
      mode_ = std::clamp(index, 0, kAvailableSourceModeMax);
      update_access_label();
      if (on_mode_change_)
        on_mode_change_(mode_);
    };
  }

  void set_mode(int mode) {
    // Keep restored/host-written values inside the descriptor's declared
    // topology. AU instrument builds intentionally expose no input bus,
    // while the AU effect variant exposes Main In only.
    mode_ = std::clamp(mode, 0, kAvailableSourceModeMax);
    set_selected_silent(mode_);
    update_access_label();
  }
  int mode() const { return mode_; }
  void set_on_mode_change(std::function<void(int)> callback) {
    on_mode_change_ = std::move(callback);
  }

  void paint(editor_canvas::Canvas &canvas) override {
    const auto b = local_bounds();
    const auto body = mode_ == 0   ? editor_canvas::Color::rgba8(38, 40, 43)
                      : mode_ == 1 ? editor_canvas::Color::rgba8(28, 93, 101)
                                   : editor_canvas::Color::rgba8(74, 71, 103);
    canvas.set_fill_color(body);
    canvas.fill_rounded_rect(0.5f, 0.5f, std::max(1.0f, b.width - 1.0f),
                             std::max(1.0f, b.height - 1.0f),
                             std::max(2.0f, b.height * 0.18f));
    canvas.set_stroke_color(editor_canvas::Color::rgba8(210, 207, 193));
    canvas.set_line_width(0.8f);
    canvas.stroke_rounded_rect(0.5f, 0.5f, std::max(1.0f, b.width - 1.0f),
                               std::max(1.0f, b.height - 1.0f),
                               std::max(2.0f, b.height * 0.18f));
    canvas.set_font_full("Roboto Mono", std::max(3.0f, b.height * 0.40f), 700,
                         0, 0.35f);
    canvas.set_text_align(editor_canvas::TextAlign::center);
    canvas.set_fill_color(editor_canvas::Color::rgba8(241, 239, 229));
    canvas.fill_text(mode_ == 0   ? "MIDI"
                     : mode_ == 1 ? "MAIN IN"
                                  : "SIDECHAIN",
                     b.width * 0.5f, b.height * 0.63f);
    canvas.set_fill_color(editor_canvas::Color::rgba8(241, 239, 229));
    const float arrow_x = b.width - std::max(2.0f, b.height * 0.34f);
    const float arrow_y = b.height * 0.50f;
    const editor_canvas::Canvas::Point2D arrow[] = {
        {arrow_x - b.height * 0.16f, arrow_y - b.height * 0.10f},
        {arrow_x + b.height * 0.16f, arrow_y - b.height * 0.10f},
        {arrow_x, arrow_y + b.height * 0.14f},
    };
    canvas.fill_path(arrow, 3);
    // ComboBox's inherited event path owns the dropdown. The compact painted
    // field keeps the faceplate treatment while the popup itself gets the
    // shared Pulp checkmark/hover/keyboard behavior.
  }

private:
  void update_access_label() {
    set_access_label(std::string("Source: ") +
                     (mode_ == 0   ? "Synth (MIDI)"
                      : mode_ == 1 ? "Main In (host routed)"
                                   : "Sidechain (host routed)"));
    request_repaint();
  }

  int mode_ = 0;
  std::function<void(int)> on_mode_change_;
};

#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)

/// Control-thread picker for sources supplied by a Pulp host.
///
/// The catalog is deliberately injected by the host.  Beadsy never asks an
/// AU/VST3/CLAP adapter to enumerate a DAW project, and an external DAW can
/// leave the picker unattached while retaining ownership of its routing menu.
/// Catalog callbacks only mark the view dirty; the host/editor control thread
/// calls refresh_routes() (or refresh_if_needed()) to touch view state.
class AudioRoutePicker final : public editor_view::ComboBox {
public:
  explicit AudioRoutePicker(std::size_t bus_index = 0,
                            std::size_t channel_index = 0)
      : bus_index_(bus_index), channel_index_(channel_index) {
    set_id(std::string("beadsy-audio-route-") +
           (channel_index_ == 0 ? "left" : "right"));
    set_access_label(channel_label() + ": host-owned routing menu");
    set_access_disabled("true");
    // Keep the no-catalog state legible inside the compact lower bay.  The
    // accessibility label carries the full host-routing explanation; the
    // visible placeholder must fit without an ellipsis or implying a hidden
    // hardware jack.
    set_items({placeholder_label()});
    set_selected_silent(0);
    on_change = [this](int index) { on_change_route(index); };
  }

  // The host catalog is non-owning and may be torn down before the editor
  // (notably during standalone shutdown). Do not call back into that possibly
  // dead object from the view destructor; the observer token makes any late
  // catalog notification a no-op after this view has gone away.
  ~AudioRoutePicker() override {
    lifetime_.reset();
    catalog_ = nullptr;
  }

  /// Attach a host catalog.  The catalog contract has one callback slot;
  /// therefore observation is opt-in and is safe only when this picker owns
  /// a per-editor catalog instance.  Shared catalogs should pass false and
  /// call refresh_routes() from their host control-thread fan-out instead.
  void set_catalog(pulp::host::AudioRouteCatalog *catalog,
                   bool observe_changes = false) {
    detach_catalog();
    catalog_ = catalog;
    if (!catalog_) {
      set_items({placeholder_label()});
      set_selected_silent(0);
      update_enabled_state();
      return;
    }
    if (observe_changes) {
      observing_changes_ = true;
      const std::weak_ptr<int> lifetime = lifetime_;
      catalog_->set_change_callback([this, lifetime] {
        if (lifetime.expired())
          return;
        // AudioRouteCatalog is a control-thread seam.  Do not
        // enumerate or mutate a View from a notification; the next
        // control-thread refresh consumes this flag.
        refresh_pending_.store(true, std::memory_order_release);
      });
    }
    refresh_routes();
  }

  pulp::host::AudioRouteCatalog *catalog() const { return catalog_; }

  void set_bus_index(std::size_t bus_index) {
    if (bus_index_ == bus_index)
      return;
    bus_index_ = bus_index;
    if (catalog_)
      refresh_routes();
  }
  std::size_t bus_index() const { return bus_index_; }

  /// Re-enumerate on the host/editor control thread and preserve the
  /// catalog's connected stable ID when it is still present.
  void refresh_routes() {
    refresh_pending_.store(false, std::memory_order_release);
    if (!catalog_) {
      update_enabled_state();
      return;
    }

    const auto routes = catalog_->enumerate();
    const auto connected = [&] {
      if constexpr (requires {
                      catalog_->connected_route_channel(bus_index_,
                                                        channel_index_);
                    }) {
        return catalog_->connected_route_channel(bus_index_, channel_index_);
      } else {
        return catalog_->connected_route(bus_index_);
      }
    }();
    route_ids_.clear();
    std::vector<std::string> labels;
    labels.emplace_back(channel_label());
    int selected = 0;
    for (const auto &route : routes) {
      route_ids_.push_back(route.stable_id);
      std::string label =
          route.display_name.empty() ? route.stable_id : route.display_name;
      const char *kind = "Internal";
      switch (route.kind) {
      case pulp::host::AudioRouteKind::PhysicalInput:
        kind = "Input";
        break;
      case pulp::host::AudioRouteKind::Track:
        kind = "Track";
        break;
      case pulp::host::AudioRouteKind::Instrument:
        kind = "Instrument";
        break;
      case pulp::host::AudioRouteKind::Bus:
        kind = "Bus";
        break;
      case pulp::host::AudioRouteKind::File:
        kind = "File";
        break;
      case pulp::host::AudioRouteKind::Internal:
        break;
      }
      label = std::string(kind) + ": " + label;
      if (route.channels > 0)
        label += " (" + std::to_string(route.channels) + " ch)";
      if (!route.available)
        label += " — unavailable";
      labels.push_back(std::move(label));
      if (!connected.empty() && route.stable_id == connected)
        selected = static_cast<int>(route_ids_.size());
    }
    set_items(std::move(labels));
    set_selected_silent(selected);
    update_enabled_state();
    if (selected > 0)
      set_access_label(channel_label() + ": " + selected_text() +
                       " (host-owned)");
  }

  void refresh_if_needed() {
    if (refresh_pending_.load(std::memory_order_acquire))
      refresh_routes();
  }

  bool has_routes() const { return !route_ids_.empty(); }

  void set_on_route_connected(
      std::function<void(std::size_t, std::string_view)> callback) {
    on_route_connected_ = std::move(callback);
  }

  void set_on_channel_route_connected(
      std::function<void(std::size_t, std::size_t, std::string_view)> callback) {
    on_channel_route_connected_ = std::move(callback);
  }

private:
  void detach_catalog() {
    if (catalog_ && observing_changes_)
      catalog_->set_change_callback({});
    catalog_ = nullptr;
    observing_changes_ = false;
    route_ids_.clear();
    refresh_pending_.store(false, std::memory_order_release);
  }

  void update_enabled_state() {
    const bool enabled =
        catalog_ != nullptr && source_mode_ != 0 && has_routes();
    set_enabled(enabled);
    // Host routing is still represented by the descriptor and the source
    // parameter, but the route menu itself belongs to the host. Keep this
    // view available to the editor characterization tests (which inject a
    // catalog and exercise the ComboBox seam) while product editors stay free
    // of an inert duplicate menu.
#if defined(BEADSY_SHOW_ROUTING_CONTROLS)
    set_visible(catalog_ != nullptr && source_mode_ != 0);
#else
    set_visible(false);
#endif
    set_access_disabled(enabled ? "false" : "true");
    if (!catalog_) {
      set_access_label(channel_label() + ": host-owned routing menu");
    } else if (source_mode_ == 0) {
      set_access_label(
          channel_label() +
          ": MIDI synth selected; host input routing unavailable");
    } else if (!has_routes()) {
      set_access_label(channel_label() + ": no host sources available");
    }
  }

  std::string channel_label() const {
    return channel_index_ == 0 ? "Input L" : "Input R";
  }

  std::string placeholder_label() const {
    // The printed IN L / IN R legends already identify the channel.  A short
    // source token keeps the native ComboBox fully legible at the panel's
    // reference width while the accessibility label remains descriptive.
    // The printed IN L / IN R legends sit immediately above these fields.
    // Keep the live value short enough to remain fully visible at the
    // reference width while retaining an unmistakable channel distinction.
    return channel_index_ == 0 ? "L IN" : "R IN";
  }

  std::size_t bus_index_ = 0;
  std::size_t channel_index_ = 0;
  pulp::host::AudioRouteCatalog *catalog_ = nullptr;
  std::shared_ptr<int> lifetime_ = std::make_shared<int>(0);
  bool observing_changes_ = false;
  std::vector<std::string> route_ids_;
  std::atomic_bool refresh_pending_{false};
  int source_mode_ = 0;
  std::function<void(std::size_t, std::string_view)> on_route_connected_;
  std::function<void(std::size_t, std::size_t, std::string_view)>
      on_channel_route_connected_;

public:
  /// Keep the picker visible but inert while MIDI synth mode is selected.
  void set_source_mode(int mode) {
    source_mode_ = std::clamp(mode, 0, kAvailableSourceModeMax);
    set_bus_index(source_mode_ == 2 ? 1u : 0u);
    update_enabled_state();
  }

  void on_change_route(int index) {
    if (!catalog_ || index <= 0 || index > static_cast<int>(route_ids_.size()))
      return;
    const auto &route_id = route_ids_[static_cast<std::size_t>(index - 1)];
    const bool connected = [&] {
      if constexpr (requires {
                      catalog_->connect_channel(route_id, bus_index_,
                                                channel_index_);
                    }) {
        return catalog_->connect_channel(route_id, bus_index_, channel_index_);
      } else {
        return catalog_->connect(route_id, bus_index_);
      }
    }();
    if (!connected) {
      refresh_routes();
      set_access_label(channel_label() +
                       ": route unavailable; use the host routing menu");
      return;
    }
    if (on_route_connected_)
      on_route_connected_(bus_index_, route_id);
    if (on_channel_route_connected_)
      on_channel_route_connected_(bus_index_, channel_index_, route_id);
    set_access_label(channel_label() + ": " + selected_text() +
                     " (host-owned)");
  }
};

#endif

class InputBusControl final : public editor_view::View {
public:
  InputBusControl() {
    set_id("beadsy-input-bus");
    set_access_role(editor_view::View::AccessRole::button);
    set_focusable(true);
    set_source(0);
  }
  void set_source(int source) {
    source_ = source >= 1 ? 1 : 0;
    set_access_label(std::string("Audio bus: ") +
                     (source_ == 0 ? "Main In" : "Sidechain"));
    request_repaint();
  }
  int source() const { return source_; }
  void set_on_press(std::function<void()> callback) {
    on_press_ = std::move(callback);
  }
  void paint(editor_canvas::Canvas &canvas) override {
    const auto b = local_bounds();
    canvas.set_fill_color(editor_canvas::Color::rgba8(31, 35, 39));
    canvas.fill_rounded_rect(0.5f, 0.5f, std::max(1.0f, b.width - 1.0f),
                             std::max(1.0f, b.height - 1.0f), b.height * 0.18f);
    canvas.set_stroke_color(editor_canvas::Color::rgba8(112, 124, 130));
    canvas.set_line_width(0.8f);
    canvas.stroke_rounded_rect(0.5f, 0.5f, std::max(1.0f, b.width - 1.0f),
                               std::max(1.0f, b.height - 1.0f),
                               b.height * 0.18f);
    canvas.set_fill_color(editor_canvas::Color::rgba8(232, 236, 229));
    canvas.set_font_full("Roboto Mono", std::max(3.0f, b.height * 0.28f), 700,
                         0, 0.25f);
    canvas.set_text_align(editor_canvas::TextAlign::center);
    canvas.fill_text(source_ == 0 ? "BUS  MAIN IN" : "BUS  SIDECHAIN",
                     b.width * 0.5f, b.height * 0.63f);
  }
  void on_mouse_down(editor_view::Point) override {
    if (on_press_)
      on_press_();
  }
  bool on_key_event(const editor_view::KeyEvent &event) override {
    if (!event.is_down)
      return false;
    if (event.key == editor_view::KeyCode::enter ||
        event.key == editor_view::KeyCode::space) {
      if (on_press_)
        on_press_();
      return true;
    }
    return false;
  }
  bool wants_mouse_input() const override { return true; }

private:
  int source_ = 0;
  std::function<void()> on_press_;
};

/// Small editor-owned resize affordance. Hosts still decide whether the
/// resize request is accepted; the grip makes that capability discoverable in
/// standalone windows and hosts that expose the Pulp resize callback.
class ResizeGrip final : public editor_view::View {
public:
  /// Grip footprint at a given panel unit (px per authored mm). Shared by
  /// the editor's layout and its painted lower divider so the divider's
  /// padding above the grip is the same at every size.
  static float size_for_unit(float unit) {
    return std::max(8.0f, 7.0f * unit);
  }

#if defined(BEADSY_VELLUM_EDITOR)
  explicit ResizeGrip(pulp::vellum::EditorEnv &env) : env_(env) {
#else
  explicit ResizeGrip(Beadsy &processor) : processor_(processor) {
#endif
    set_id("beadsy-resize-grip");
    set_access_role(editor_view::View::AccessRole::button);
    set_access_label("Resize editor");
    set_cursor(editor_view::View::CursorStyle::bottom_right_resize);
  }

  void paint(editor_canvas::Canvas &canvas) override {
    const auto b = local_bounds();
    const bool active = is_hovered() || dragging_;
    const auto color = active
                           ? editor_canvas::Color::rgba8(14, 14, 14, 255)
                           : editor_canvas::Color::rgba8(86, 96, 102, 210);
    canvas.set_stroke_color(color);
    canvas.set_line_width(std::max(1.0f, b.width * (active ? 0.12f : 0.08f)));
    for (int i = 1; i <= 3; ++i) {
      const float inset = b.width * (0.18f + 0.20f * static_cast<float>(i - 1));
      canvas.stroke_line(b.width - inset, b.height - 1.0f, b.width - 1.0f,
                         b.height - inset);
    }
  }

  void on_mouse_event(const editor_view::MouseEvent &event) override {
    const bool press = event.phase == editor_view::MousePhase::press ||
                       (event.phase == editor_view::MousePhase::automatic &&
                        event.is_down && !dragging_);
    const bool release = event.phase == editor_view::MousePhase::release ||
                         (event.phase == editor_view::MousePhase::automatic &&
                          !event.is_down && dragging_);
    if (press) {
      dragging_ = true;
      pointer_id_ = event.pointer_id;
      start_pointer_ = event.window_position;
      accumulated_dx_ = 0.0f;
      accumulated_dy_ = 0.0f;
      if (auto *root = detail::root_view(this))
        start_width_ = root->bounds().width;
#if defined(BEADSY_VELLUM_EDITOR)
      if (auto *host = plugin_view_host())
        start_width_ = static_cast<float>(host->get_size().width);
#endif
      set_pointer_capture(pointer_id_);
      request_repaint();
      return;
    }
    if (dragging_ && !release &&
        (event.phase == editor_view::MousePhase::drag ||
         (event.phase == editor_view::MousePhase::automatic && event.is_down) ||
         event.has_movement_delta)) {
      // Some AUv2 hosts report movement as per-event deltas while others
      // report an absolute window position. Accumulate the former so each
      // resize frame is anchored to the original press size; using only the
      // latest delta made the window jump back toward its starting size.
      if (event.has_movement_delta) {
        accumulated_dx_ += event.movement_x;
        accumulated_dy_ += event.movement_y;
      } else {
        accumulated_dx_ = event.window_position.x - start_pointer_.x;
        accumulated_dy_ = event.window_position.y - start_pointer_.y;
      }
      // The window is locked to the artwork ratio, so a diagonal drag is
      // one scalar: whichever axis moved further drives the width and the
      // height follows from the ratio the processor publishes to hosts.
      const float delta = std::abs(accumulated_dx_) >= std::abs(accumulated_dy_)
                              ? accumulated_dx_
                              : accumulated_dy_ * static_cast<float>(kPanelAspectRatio);
      const auto hints = Beadsy::panel_view_size();
      const float width = std::clamp(
          start_width_ + delta, static_cast<float>(hints.min_width),
          static_cast<float>(hints.max_width));
      const float height = width / static_cast<float>(kPanelAspectRatio);
#if defined(BEADSY_VELLUM_EDITOR)
      env_.request_resize({static_cast<uint32_t>(std::lround(width)),
                           static_cast<uint32_t>(std::lround(height))});
#else
      processor_.request_editor_resize(
          static_cast<uint32_t>(std::lround(width)),
          static_cast<uint32_t>(std::lround(height)));
#endif
      return;
    }
    if (dragging_ && release) {
      release_pointer_capture(pointer_id_);
      dragging_ = false;
      accumulated_dx_ = 0.0f;
      accumulated_dy_ = 0.0f;
      request_repaint();
    }
  }
  bool wants_mouse_input() const override { return true; }
  void on_mouse_enter() override { request_repaint(); }
  void on_mouse_leave() override { request_repaint(); }

private:
#if defined(BEADSY_VELLUM_EDITOR)
  pulp::vellum::EditorEnv &env_;
#else
  Beadsy &processor_;
#endif
  bool dragging_ = false;
  int pointer_id_ = 0;
  editor_view::Point start_pointer_{};
  float start_width_ = 350.0f;
  float accumulated_dx_ = 0.0f;
  float accumulated_dy_ = 0.0f;
};

/// Brightness of the latched SEED LED at a wall-clock millisecond count: the
/// firmware's 2048 ms triangle, scaled to run from a quarter to full. Pure so
/// a test can pin it without painting.
inline double seed_latch_breath(long long milliseconds) {
  int triangle = static_cast<int>((milliseconds & 2047) >> 2);
  triangle = triangle >= 256 ? 511 - triangle : triangle;
  return ((triangle * 3 >> 2) + 64) / 255.0;
}

class BeadsyEditor final : public editor_view::View {
public:
#if defined(BEADSY_VELLUM_EDITOR)
  BeadsyEditor(pulp::vellum::EditorEnv &env, pulp::format::Processor &processor)
      : processor_(static_cast<Beadsy &>(processor)), store_(processor.state()),
        env_(env),
#else
  BeadsyEditor(Beadsy &processor, pulp::state::StateStore &store)
      : processor_(processor), store_(store),
#endif
        panel_(editor_canvas::SvgImage::from_string(kBeadsyPanelSvg)) {
    set_id("beadsy-editor");
    set_background_color(editor_canvas::Color::rgba8(22, 21, 19));
    build_controls();
    layout_controls();
    // Internal LFOs publish a played value for bound controls. Keep the
    // editor ticking so knobs and other animated indicators visibly follow
    // that value while audio or host automation is running.
    set_continuous_repaint(true);
  }

#if defined(BEADSY_VELLUM_EDITOR)
  pulp::format::ViewSize editor_view_size() const {
    auto size = Beadsy::panel_view_size();
    size.design_width = size.preferred_width;
    size.design_height = size.preferred_height;
    return size;
  }

  // The editor draws only 2D content (the SVG faceplate, text, rings and
  // arcs), so the host paints it on the CPU and builds no GPU stack.
  static bool editor_paints_on_cpu() { return true; }

  void editor_opened() {
#if defined(BEADSY_UI_PROOF)
    install_ui_proof(store_, *this);
#endif
  }

  void editor_idle() {
    advance_display_modulation();
    for (const auto &control : controls_) {
      if (const auto shown = store_.displayed_modulation(control.id))
        control.knob->set_modulated_value(*shown);
      else
        control.knob->clear_modulated_value();
    }
  }
#endif

  void on_resized() override { layout_controls(); }
  /// The host lays the window out with one Yoga pass over the whole tree.
  /// Owning the children's layout makes that pass call layout_children()
  /// here instead of applying Yoga's own rects to the controls after the
  /// editor's size was applied, which left every control at the size the
  /// editor was constructed with (0 x 0, so the 201 x 364 fallback).
  bool owns_child_layout() const override { return true; }
  void layout_children() override {
    editor_view::View::layout_children();
#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
    if (route_picker_left_ || route_picker_right_) {
      if (route_picker_left_)
        route_picker_left_->refresh_if_needed();
      if (route_picker_right_)
        route_picker_right_->refresh_if_needed();
      const auto bus = static_cast<std::size_t>(
          source_mode_ && source_mode_->mode() == 2);
      // Pickers are channel-indexed, while the catalog's legacy
      // connected_route() accessor is bus-indexed.  Prefer the channel-aware
      // accessor so independent L/R selections survive refreshes and so a
      // sidechain refresh cannot overwrite the main-bus identity.  The
      // fallback keeps this compatible with older host catalog SDKs.
      for (std::size_t channel = 0; channel < 2; ++channel) {
        auto *picker = channel == 0 ? route_picker_left_ : route_picker_right_;
        if (!picker || !picker->catalog())
          continue;
        const auto identity = [&] {
          if constexpr (requires {
                          picker->catalog()->connected_route_channel(bus,
                                                                     channel);
                        }) {
            return picker->catalog()->connected_route_channel(bus, channel);
          } else {
            return picker->catalog()->connected_route(bus);
          }
        }();
        processor_.set_route_identity(channel, identity);
      }
    }
#endif
    layout_controls();
  }

  void paint(editor_canvas::Canvas &canvas) override {
    const auto b = local_bounds();
#if !defined(BEADSY_VELLUM_EDITOR)
    advance_display_modulation();
#endif
    if (detail::host_diagnostics_enabled() && (++diag_paint_count_ % 60) == 1) {
      const auto shown = store_.displayed_modulation(kFreeze);
      pulp::runtime::log_info(
          "[beadsy-diag] paint n={} bounds={}x{} freeze_base={} freeze_mod={} freeze_shown={} lfo1={} time_shown={}",
          diag_paint_count_, b.width, b.height, store_.get_value(kFreeze),
          store_.get_modulated(kFreeze), shown ? *shown : -1.0f,
          processor_.lfo_generator(0).enabled,
          store_.displayed_modulation(kTime).value_or(-1.0f));
    }
    // Keep the authored faceplate aspect ratio invariant. Hosts are allowed
    // to hand an editor an arbitrary rectangle (especially while restoring a
    // saved plug-in window); stretching the SVG independently in X/Y makes
    // its small printed symbols drift away from the native controls and can
    // clip the utility artwork at the edge of a narrow resize. The native
    // controls use this same content rect below.
    // Keep the authored scale locked to width. The compact product frame
    // intentionally crops only the unused lower bay; shrinking the scale to
    // fit height would move Density and make the upper controls float.
    const float content_scale = b.width / 200.693f;
    const float content_width = 200.693f * content_scale;
    const float content_height = 364.252f * content_scale;
    const float content_x = (b.width - content_width) * 0.5f;
    const float content_y = std::max(0.0f, (b.height - content_height) * 0.5f);
    const float panel_sx = content_width / 70.8f;
    const float panel_sy = content_height / 128.5f;
    // Everything up to the stateful controls is static artwork: the
    // substrate, the faceplate, its masks and the printed labels.
    const auto paint_faceplate = [&] {
      // The Illustrator/SVG panel is an opaque white faceplate in the physical
      // module, but the exported scene intentionally carries transparent paper
      // so its vector flourishes remain composable. Paint the substrate before
      // rendering the retained scene; otherwise the source artwork is shown
      // over the editor's dark fallback background and its fine ink disappears.
      canvas.set_fill_color(editor_canvas::Color::rgba8(248, 248, 246, 255));
      canvas.fill_rect(0.0f, 0.0f, b.width, b.height);
      bool drew_panel = false;
#if defined(BEADSY_HAS_PANEL_PNG)
      if (canvas.supports_image_draw()) {
        drew_panel = canvas.draw_image_from_static_data_rect(
            panel_asset::kPng, panel_asset::kPngSize, 0.0f, 0.0f, 2203.0f,
            4000.0f, content_x, content_y, content_width, content_height);
      }
#endif
      if (!drew_panel && panel_.is_valid()) {
        panel_.render(canvas, content_x, content_y, content_width,
                      content_height);
        drew_panel = true;
      }
      if (!drew_panel) {
        canvas.set_fill_color(editor_canvas::Color::rgba8(22, 21, 19));
        canvas.fill_rect(0, 0, b.width, b.height);
      }
      // Keep the faceplate's cyan, orange, and magenta utility strips and their
      // printed symbols. They are part of the reviewed straight-on artwork and
      // sit below the three black utility pots; the native caps are painted on
      // top of the actual control footprints, so no color can bleed above a
      // knob. Earlier broad tail masks erased those details and made the panel
      // visibly unlike the source.
      // The lower jack field is a host-routing surface in software. Remove the
      // physical socket and dotted-wire artwork while retaining the original
      // printed IN L / IN R legends and the bottom border. A
      // broad lower-panel wipe used here previously erased those legends and
      // left a conspicuous blank block in the editor.
      // The imported panel is composited over the same warm faceplate substrate
      // painted above.  Using pure white here leaves visible rectangular seams
      // wherever a removed construction line or jack is masked.
      canvas.set_fill_color(editor_canvas::Color::rgba8(248, 248, 246, 255));
      const auto panel_rect = [&](float x, float y, float w, float h) {
        canvas.fill_rect(content_x + x * panel_sx,
                         content_y + (128.5f - (y + h)) * panel_sy,
                         w * panel_sx, h * panel_sy);
      };
      // Leave the source artwork beneath the large TIME/PITCH pots intact. The
      // printed rosettes and colored geometry run directly under the hardware
      // caps in the reference panel; clearing circular regions here introduced
      // the visible white padding ring and erased those details.
      // Keep the original dotted runs.  They are printed artwork that visually
      // explains the relationship between each utility control and its former
      // hardware destination; removing the jacks does not remove those guides.
      // A previous broad mask erased the guides and clipped the cyan/yellow/
      // magenta source symbols below them.  The jack silhouettes are cleared by
      // the small, local masks below instead.
      // The physical socket row and the grey output-jack illustration are not
      // functional in a software plug-in. Keep the printed labels above it.
      // Four old hardware socket outlines sit below the printed labels. Clear
      // their silhouettes with small circular masks so the label glyphs remain
      // completely intact.
      for (const float x : {6.5f, 18.0f, 33.4f, 46.0f}) {
        canvas.fill_circle(content_x + x * panel_sx,
                           content_y + (128.5f - 17.2f) * panel_sy,
                          3.4f * std::min(panel_sx, panel_sy));
      }
      // The old output-jack illustration occupies the right-most lower bay;
      // remove that bay while preserving the panel border and printed density
      // label above it.
      panel_rect(47.0f, 0.0f, 23.8f, 31.0f);
      // Clear the complete lower divider. The old mask stopped at the center
      // of the panel, leaving the imported line visibly coloured on its right
      // half in Logic captures.
      panel_rect(4.0f, 16.7f, 62.8f, 2.2f);
      // Replace the partly grey, partly white lower border as one continuous
      // faceplate stroke after masking the old output bay.
      panel_rect(3.5f, 9.0f, 65.3f, 1.1f);
      canvas.set_fill_color(editor_canvas::Color::rgba8(189, 188, 188));
      panel_rect(3.5f, 9.25f, 65.3f, 0.60f);
      canvas.set_fill_color(editor_canvas::Color::rgba8(248, 248, 246, 255));
      // FREEZE and SEED were labels for removed hardware jack controls. Keep
      // the stereo IN L / IN R legends above the software route pickers, while
      // removing only these two obsolete legends from the reclaimed row.
      panel_rect(22.0f, 22.0f, 13.0f, 5.0f);
      panel_rect(36.0f, 22.0f, 11.0f, 5.0f);
      // The imported panel also contains the original hardware IN L / IN R
      // legends below the software route pickers.  The software legends are
      // intentionally kept above the pickers, alongside SOURCE, so clear only
      // these lower duplicates before the native controls are placed.
      panel_rect(5.0f, 18.0f, 14.0f, 8.0f);
      panel_rect(52.0f, 18.0f, 14.0f, 8.0f);
#if !defined(BEADSY_SHOW_ROUTING_CONTROLS)
      // Product editors do not duplicate the host's project/track routing
      // menu. Clear the whole reclaimed lower bay, from the printed
      // SOURCE/IN L/IN R row down to the window edge, as one faceplate strip;
      // the lower trim labels are painted after this mask.
      const float bay_top = content_y + (128.5f - 27.0f) * panel_sy;
      canvas.fill_rect(0.0f, bay_top, b.width, std::max(0.0f, b.height - bay_top));
      // The product divider replaces the old bottom border and sits a fixed
      // small distance above the resize grip at every window size, so a
      // proportional resize never opens a blank band beneath it.
      const float grip_unit = std::min(panel_sx, panel_sy);
      const float divider_height = 0.9f * grip_unit;
      const float divider_y = b.height - ResizeGrip::size_for_unit(grip_unit) -
                              0.6f * grip_unit - divider_height;
      canvas.set_fill_color(editor_canvas::Color::rgba8(189, 188, 188));
      canvas.fill_rect(content_x + 3.5f * panel_sx, divider_y, 65.3f * panel_sx,
                       divider_height);
#endif
      // These four attenurandomizer trims are product controls in both the
      // instrument and FX. Their destinations sit below the dashed guides, so
      // paint the names on every artwork path (including the authorized panel)
      // after any host-routing mask has been applied.
      paint_attenurandomizer_labels(canvas, content_x, content_y, panel_sx,
                                    panel_sy);
      if (std::string_view(kBeadsyPanelSourceStatus) ==
          "independent scaffold; authorized artwork unavailable") {
        paint_scaffold_labels(canvas, b.width, b.height);
      }
    };
#if defined(BEADSY_VELLUM_EDITOR)
    // The faceplate is a large vector drawing. On a canvas that keeps layers
    // across frames it is rasterized once per size and scale into a cacheable
    // layer, and later frames draw that layer. The handle is kept for the
    // process, so a reopened editor at the same size reuses the layer. Any
    // other canvas, or an empty editor, paints the faceplate directly.
    if (canvas.supports(editor_canvas::CanvasCapability::retained_layer_cache) &&
        b.width > 0.0f && b.height > 0.0f) {
      const auto m = canvas.current_transform();
      const FaceplateKey key{b.width, b.height, m.a, m.d};
      auto &cache = faceplate_cache();
      bool drawn_directly = false;
      const bool miss = !(cache.key == key) || !canvas.layer_valid(cache.layer);
      if (miss && !(cache.pending == key)) {
        // A miss at a size or scale other than the last miss's is painted
        // directly and only remembered. During a live resize every frame
        // is a new size, so no layer is recorded and dropped per frame; the
        // first frame of an open pays no recording either. The layer is
        // recorded when the next miss is at the same size and scale.
        canvas.invalidate_layer(cache.layer);
        cache = {};
        cache.pending = key;
        paint_faceplate();
        drawn_directly = true;
      } else if (miss) {
        canvas.invalidate_layer(cache.layer);
        cache = {};
        cache.pending = key;
        // A null begin_layer handle still pairs with end_layer: the base
        // canvas saves state and clips before returning it, and its
        // end_layer restores, so the faceplate is then painted straight
        // through. A layer that cannot be sealed is dropped and recorded
        // again next frame.
        const auto opened =
            canvas.begin_layer({0.0f, 0.0f, b.width, b.height}, /*cacheable=*/true);
        paint_faceplate();
        const auto sealed = canvas.end_layer();
        if (opened && sealed) {
          cache = {key, sealed};
        } else {
          // Nothing opened: the paint above already reached the canvas. A
          // layer that opened but did not seal holds that paint, so draw again.
          if (opened)
            paint_faceplate();
          drawn_directly = true;
        }
      }
      if (!drawn_directly)
        canvas.draw_layer(cache.layer);
    } else {
      paint_faceplate();
    }
#else
    paint_faceplate();
#endif
    // Standalone's retained compositor can leave small native views beneath
    // the imported faceplate. Repaint the stateful circular controls in the
    // same layer so their visible state cannot regress by host format.
    const auto paint_button = [&](float cx_mm, float cy_mm, float radius_mm,
                                  editor_canvas::Color fill) {
      const float scale = std::min(panel_sx, panel_sy);
      const float cx = content_x + cx_mm * panel_sx;
      const float cy = content_y + (128.5f - cy_mm) * panel_sy;
      canvas.set_fill_color(fill);
      canvas.fill_circle(cx, cy, radius_mm * scale);
      canvas.set_stroke_color(editor_canvas::Color::rgba8(42, 43, 42));
      canvas.set_line_width(std::max(0.8f, radius_mm * scale * 0.10f));
      canvas.stroke_circle(cx, cy, radius_mm * scale);
    };
    // The faces show the value the DSP plays: an internal LFO assigned to a
    // button publishes its modulated value, and the painted state must
    // follow it exactly as the knobs do, not the stored base value.
    const auto off = editor_canvas::Color::rgba8(239, 238, 228);
    const auto on = editor_canvas::Color::rgba8(205, 214, 103);
    paint_button(8.7f, 110.5f, 3.4f,
                 effective_display_value(kFreeze) >= 0.5f ? on : off);
    {
      // Latched: the hardware LED fades between a quarter and full
      // brightness on a 2 s triangle; held: steady; off: unlit.
      const auto seed_off = editor_canvas::Color::rgba8(226, 225, 217);
      const long seed_state = std::lround(effective_display_value(kSeedMode));
      auto face = seed_state == 0 ? seed_off : on;
      if (seed_state >= 2) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
        const float t = static_cast<float>(seed_latch_breath(ms));
        const auto mix = [&](float a, float b) {
          return static_cast<uint8_t>(std::lround(a + (b - a) * t));
        };
        face = editor_canvas::Color::rgba8(mix(226.0f, 205.0f), mix(225.0f, 214.0f),
                                         mix(217.0f, 103.0f));
      }
      paint_button(62.0f, 110.5f, 3.2f, face);
    }
    // Cover the authored quality LED before drawing the single quality button.
    const auto mask_faceplate = [&](float cx_mm, float cy_mm, float radius_mm) {
      const float scale = std::min(panel_sx, panel_sy);
      canvas.set_fill_color(editor_canvas::Color::rgba8(248, 248, 246));
      canvas.fill_circle(content_x + cx_mm * panel_sx,
                         content_y + (128.5f - cy_mm) * panel_sy,
                         radius_mm * scale);
    };
    // These four tiny marks are the authored hardware mounting/LED artwork;
    // software state is represented only by the large native button faces.
    mask_faceplate(3.55f, 114.7f, 2.4f);
    mask_faceplate(67.25f, 114.7f, 2.4f);
    mask_faceplate(32.2f, 86.9f, 2.8f);
    mask_faceplate(3.55f, 55.5f, 2.4f);
    // Preserve the authored dotted guide runs. The old construction-dot mask
    // cut their first segment and produced the visible gaps below the trims.
    static constexpr editor_canvas::Color quality_colors[] = {
        editor_canvas::Color::rgba8(48, 174, 210),
        editor_canvas::Color::rgba8(205, 214, 103),
        editor_canvas::Color::rgba8(234, 166, 27),
        editor_canvas::Color::rgba8(211, 59, 97),
    };
    paint_button(35.7f, 83.24f, 3.5f,
                 quality_colors[std::clamp(static_cast<int>(std::lround(
                     effective_display_value(kQuality))), 0, 3)]);
    static constexpr editor_canvas::Color assign_colors[] = {
        editor_canvas::Color::rgba8(24, 165, 175),
        editor_canvas::Color::rgba8(234, 166, 27),
        editor_canvas::Color::rgba8(211, 59, 97),
    };
    paint_button(7.1f, 51.7f, 3.5f,
                 assign_colors[assign_button_ ? assign_button_->destination() : 0]);
  }


  /// Target selected by the native right-click context interaction. Hosts
  /// can use this seam to present their native modulation menu.
  std::optional<pulp::state::ParamID> modulation_context_target() const {
    return context_target_;
  }
  void open_modulation_context(pulp::state::ParamID id) {
    context_target_ = id;
  }
  void clear_modulation_context() { context_target_.reset(); }
  ModeControl *source_mode_control() const { return source_mode_; }
  PushButtonControl *quality_control() const { return push_button_; }
  AssignButtonControl *assign_control() const { return assign_button_; }
#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
  AudioRoutePicker *audio_route_picker() const { return route_picker_left_; }
  AudioRoutePicker *audio_route_picker_right() const { return route_picker_right_; }
  void set_audio_route_catalog(pulp::host::AudioRouteCatalog *catalog,
                               bool observe_changes = false) {
    if (!route_picker_left_ && !route_picker_right_)
      return;
    if (catalog) {
      const auto bus = static_cast<std::size_t>(
          source_mode_ && source_mode_->mode() == 2);
      for (std::size_t channel = 0; channel < 2; ++channel) {
        const auto saved = processor_.route_identity(channel);
        const auto connected = [&] {
          if constexpr (requires {
                          catalog->connected_route_channel(bus, channel);
                        }) {
            return catalog->connected_route_channel(bus, channel);
          } else {
            return catalog->connected_route(bus);
          }
        }();
        if (!saved.empty() && connected.empty())
          [&] {
            if constexpr (requires {
                            catalog->connect_channel(saved, bus, channel);
                          }) {
              (void)catalog->connect_channel(saved, bus, channel);
            } else {
              (void)catalog->connect(saved, bus);
            }
          }();
        const auto rebound = [&] {
          if constexpr (requires {
                          catalog->connected_route_channel(bus, channel);
                        }) {
            return catalog->connected_route_channel(bus, channel);
          } else {
            return catalog->connected_route(bus);
          }
        }();
        if (!rebound.empty())
          processor_.set_route_identity(channel, rebound);
      }
    }
    if (route_picker_left_)
      route_picker_left_->set_catalog(catalog, observe_changes);
    if (route_picker_right_)
      route_picker_right_->set_catalog(catalog, false);
  }
#endif

  /// The processor this editor edits (proofs and host tests read LFO state).
  Beadsy &processor() const { return processor_; }

#if defined(BEADSY_LAB_VARIANT)
  struct PanelMenuSession {
    editor_view::ContextMenu *menu = nullptr;
  };

  /// Rows of the panel menu. Source is three radio-style rows (the hardware
  /// has one patch cable; the software has one selected input), then the
  /// software VCA. Rebuilt after every change so the checked row is always
  /// the live value.
  std::vector<editor_view::ContextMenu::Item>
  panel_menu_items(const std::shared_ptr<PanelMenuSession> &session) {
    using Item = editor_view::ContextMenu::Item;
    const auto alive = import_binding_lifetime_token();
    const auto refresh = [alive, this, session] {
      if (alive.expired() || !session->menu)
        return;
      session->menu->set_items(panel_menu_items(session));
      request_repaint();
    };
    std::vector<Item> items;
    items.push_back(Item::make_header("Source"));
    const int current = std::clamp(
        static_cast<int>(std::lround(parameter_value(kMode))), 0,
        kAvailableSourceModeMax);
    const char *names[] = {"Internal synth", "Main In", "Side Chain"};
    for (int mode = 0; mode <= kAvailableSourceModeMax; ++mode) {
      items.push_back(Item::make_toggle(
          40 + mode, names[mode], current == mode,
          [alive, this, mode, refresh](const Item &item) {
            if (alive.expired())
              return;
            // A radio: selecting a row makes it the source; unchecking the
            // current row keeps it, there is always exactly one source.
            if (item.checked) {
              begin_parameter(kMode);
              set_parameter(kMode, static_cast<float>(mode));
              end_parameter(kMode);
            }
            refresh();
          }));
    }
    items.push_back(Item::make_separator());
    // The gate is the VCA a rack puts after the module when the module is
    // the voice: it shapes the internal synth. With audio patched in, the
    // output is the processed signal and the keys only seed grains, so the
    // rows stay visible but inert.
    const bool synth_source = current == 0;
    auto gate = Item::make_toggle(
        45, synth_source ? "Note Gate" : "Note Gate (internal synth)",
        parameter_value(kNoteGate) >= 0.5f, [alive, this](const Item &item) {
          if (alive.expired())
            return;
          begin_parameter(kNoteGate);
          set_parameter(kNoteGate, item.checked ? 1.0f : 0.0f);
          end_parameter(kNoteGate);
        });
    gate.enabled = synth_source;
    items.push_back(std::move(gate));
    const auto *release_info = store_.info(kNoteRelease);
    auto release = Item::make_slider(
        46, "Release",
        release_info ? release_info->range.normalize(parameter_value(kNoteRelease)) : 0.0f,
        0.01f, [alive, this, refresh](const Item &item) {
          if (alive.expired())
            return;
          if (const auto *info = store_.info(kNoteRelease)) {
            begin_parameter(kNoteRelease);
            set_parameter(kNoteRelease, info->range.denormalize(item.normalized_value));
            end_parameter(kNoteRelease);
          }
        });
    {
      std::ostringstream text;
      text << static_cast<int>(std::lround(parameter_value(kNoteRelease))) << " ms";
      release.value_label = text.str();
    }
    release.enabled = synth_source;
    items.push_back(std::move(release));
    return items;
  }

  /// Lab builds: the panel's own menu (secondary press on bare faceplate).
  /// Public so tests can drive it.
  editor_view::ContextMenu *show_panel_menu(editor_view::Point position) {
    auto *root = detail::root_view(this);
    if (!root)
      return nullptr;
    auto session = std::make_shared<PanelMenuSession>();
    const auto alive = import_binding_lifetime_token();
    session->menu = detail::ModulationContextMenu::show(
        root, detail::local_to_root(this, position), panel_menu_items(session),
        [alive, this, session](std::optional<int>) {
          session->menu = nullptr;
          if (!alive.expired())
            request_repaint();
        });
    if (session->menu)
      session->menu->set_min_width(250.0f);
    return session->menu;
  }

  /// Text on the Source chip for a source mode.
  static const char *source_chip_label(int mode) {
    static const char *const names[] = {"SOURCE  INTERNAL", "SOURCE  MAIN IN",
                                        "SOURCE  SIDE CHAIN"};
    return names[std::clamp(mode, 0, 2)];
  }
  int source_mode() const {
    return std::clamp(static_cast<int>(std::lround(parameter_value(kMode))), 0,
                      kAvailableSourceModeMax);
  }
  SourceChip *source_chip() const { return source_chip_; }
  HelpButton *help_button() const { return help_button_; }
  HelpPanel *help_panel() const { return help_panel_; }

  /// Opens the help and acknowledgement panel over the whole editor. It is a
  /// framework overlay, so Escape and the host's outside-click path close it
  /// the same way they close a menu. Public so tests and proofs can drive it.
  HelpPanel *show_help() {
    if (help_panel_)
      return help_panel_;
    auto *root = detail::root_view(this);
    if (!root)
      return nullptr;
    auto panel = std::make_unique<HelpPanel>();
    auto *raw = panel.get();
    const auto rb = root->local_bounds();
    raw->set_position(editor_view::View::Position::absolute);
    raw->set_left(0.0f);
    raw->set_top(0.0f);
    raw->set_bounds({0.0f, 0.0f, rb.width, rb.height});
    raw->flex().preferred_width = rb.width;
    raw->flex().preferred_height = rb.height;
    const auto alive = import_binding_lifetime_token();
    raw->on_close = [this, root, raw, alive] {
      if (!alive.expired() && help_panel_ == raw)
        help_panel_ = nullptr;
      root->remove_child(raw);
    };
    raw->on_overlay_dismissed = [raw] { raw->dismiss(); };
    help_panel_ = raw;
    root->add_child(std::move(panel));
    raw->set_overlay_consumes_outside_click(true);
    raw->claim_overlay();
    request_repaint();
    return raw;
  }
#endif

  /// The modulation menu currently open from this editor, if any. Proof and
  /// host tests use it to drive the real rows; it is never owned here.
  editor_view::ContextMenu *modulation_menu() const {
    auto *root = detail::root_view(const_cast<BeadsyEditor *>(this));
    if (!root)
      return nullptr;
    for (std::size_t i = root->child_count(); i > 0; --i)
      if (auto *menu = dynamic_cast<editor_view::ContextMenu *>(root->child_at(i - 1)))
        return menu;
    return nullptr;
  }

  /// Show the same menu used by a knob's real secondary-click handler.
  /// This is public so host/editor characterization tests can exercise the
  /// complete menu lifecycle without synthesizing platform pointer events.
  editor_view::ContextMenu *
  show_modulation_context_menu(pulp::state::ParamID id,
                               editor_view::Point position) {
    auto *root = detail::root_view(this);
    if (!root)
      return nullptr;
    auto session = std::make_shared<ModulationMenuSession>();
    session->target = id;
    auto alive = import_binding_lifetime_token();
    session->menu = detail::ModulationContextMenu::show(
        root, detail::local_to_root(this, position), modulation_items_for_presentation(session),
        [alive, this, session](std::optional<int> command) {
          session->menu = nullptr;
          if (alive.expired())
            return;
          if (command == 1) {
            // Reset belongs to this control. Other targets and the two shared
            // generators keep their assignments, settings and running phase.
            processor_.clear_lfo(session->target, 0);
            processor_.clear_lfo(session->target, 1);
            if (const auto *info = store_.info(session->target)) {
              begin_parameter(session->target);
              set_parameter(session->target, info->range.default_value);
              end_parameter(session->target);
            }
          }
          clear_modulation_context();
          request_repaint();
        });
    open_modulation_context(id);
    if (session->menu)
      session->menu->set_min_width(250.0f);
    return session->menu;
  }

private:
  float effective_display_value(pulp::state::ParamID id) const {
    // StateStore publishes normalized display values for bound widgets.
    // Discrete buttons need their original parameter range (Seed 0..2,
    // Quality 0..3) before deciding which state to draw.
    const auto played = store_.displayed_modulation(id);
    const auto *info = store_.info(id);
    return played && info ? info->range.denormalize(*played) : store_.get_value(id);
  }

  struct ModulationMenuSession {
    pulp::state::ParamID target = kTime;
    std::size_t lane = 0;
    bool all_targets = false;
    editor_view::ContextMenu *menu = nullptr;
  };

  /// The overlay gets the flat progressive-disclosure rows; a native menu
  /// gets one "LFO n" submenu per lane holding that lane's rows, since a
  /// platform menu has submenus instead of rows that rebuild in place.
  std::vector<editor_view::ContextMenu::Item> modulation_items_for_presentation(
      const std::shared_ptr<ModulationMenuSession> &session) {
    using Item = editor_view::ContextMenu::Item;
#if !defined(BEADSY_HAS_NATIVE_MENUS)
    // An SDK without the native presentation only has the overlay rows.
    return modulation_menu_items(session);
#else
    if (editor_view::ContextMenu::resolve_presentation(std::nullopt) !=
        editor_view::ContextMenu::Presentation::native)
      return modulation_menu_items(session);
    std::vector<Item> items;
    const auto flat_for = [&](std::size_t lane) {
      const auto saved = session->lane;
      session->lane = lane;
      auto rows = modulation_menu_items(session);
      session->lane = saved;
      return rows;
    };
    const auto base = flat_for(session->lane);
    items.push_back(base.front());  // "Reset <target>"
    items.push_back(Item::make_separator());
    for (std::size_t lane = 0; lane != 2; ++lane) {
      const auto rows = flat_for(lane);
      const std::string prefix = "LFO " + std::to_string(lane + 1);
      Item group;
      group.id = 200 + static_cast<int>(lane);
      group.label = prefix;
      group.has_submenu = true;
      for (const auto &row : rows) {
        if (row.label == prefix) {
          auto enabled = row;
          enabled.label = "Enabled";
          group.submenu.push_back(enabled);
        } else if (row.label == "Waveform" || row.label == "Rate" || row.label == "Depth") {
          group.submenu.push_back(row);
        } else if (row.label.rfind(prefix + " -> ", 0) == 0) {
          auto target = row;
          target.label = row.label.substr(prefix.size() + 1);  // "-> Pitch"
          group.submenu.push_back(target);
        }
      }
      items.push_back(std::move(group));
    }
    for (const auto &row : base)
      if (row.label == "All targets…")
        items.push_back(row);
    return items;
#endif
  }

  std::vector<editor_view::ContextMenu::Item> modulation_menu_items(
      const std::shared_ptr<ModulationMenuSession> &session) {
    using Item = editor_view::ContextMenu::Item;
    const auto alive = import_binding_lifetime_token();
    const auto refresh = [alive, this, session] {
      if (alive.expired() || !session->menu)
        return;
      session->menu->set_items(modulation_menu_items(session));
      request_repaint();
    };
    const auto label_for = [this](pulp::state::ParamID id) {
      const auto *info = store_.info(id);
      return info ? info->name : std::string("Parameter");
    };
    const auto target_name = label_for(session->target);
    std::vector<Item> items;
    items.push_back(Item{1, "Reset " + target_name});
    items.push_back(Item::make_separator());
    for (std::size_t lane = 0; lane != 2; ++lane) {
      items.push_back(Item::make_toggle(
          10 + static_cast<int>(lane), "LFO " + std::to_string(lane + 1),
          processor_.lfo_generator(lane).enabled,
          [alive, this, session, lane, refresh](const Item &item) {
            if (alive.expired())
              return;
            auto config = processor_.lfo_generator(lane);
            config.enabled = item.checked;
            processor_.set_lfo_generator(lane, config);
            // The first activation starts on the control the user clicked.
            // Re-enabling an existing generator never changes its routing.
            bool has_target = false;
            for (pulp::state::ParamID id = kFirstModulatableParam;
                 id <= kLastModulatableParam; ++id)
              has_target |= processor_.lfo_target_enabled(id, lane);
            if (config.enabled && !has_target)
              processor_.set_lfo_target_enabled(session->target, lane, true);
            refresh();
          }));
    }
    for (std::size_t lane = 0; lane != 2; ++lane) {
      items.push_back(Item::make_toggle(
          20 + static_cast<int>(lane), "EDIT LFO " + std::to_string(lane + 1),
          session->lane == lane,
          [alive, session, lane, refresh](const Item &) {
            if (alive.expired())
              return;
            session->lane = lane;
            refresh();
          }));
    }
    const auto lane = session->lane;
    const auto config = processor_.lfo_generator(lane);
    // Keep the selected waveform name visible beside the product's four
    // directly selectable, accurately drawn waveform icons.
    items.push_back(Item::make_choice(
        30, "Waveform", {"Sine", "Triangle", "Square", "Saw"},
        static_cast<std::size_t>(config.shape),
        [alive, this, lane](const Item &item) {
          if (alive.expired())
            return;
          auto next = processor_.lfo_generator(lane);
          next.shape = static_cast<LfoModulation::Shape>(item.choice_index);
          processor_.set_lfo_generator(lane, next);
          request_repaint();
        }));
    auto rate = Item::make_slider(
        31, "Rate", std::clamp((config.rate_hz - 0.01f) / 19.99f, 0.0f, 1.0f),
        0.005f, [alive, this, lane](const Item &item) {
          if (alive.expired())
            return;
          auto next = processor_.lfo_generator(lane);
          next.rate_hz = 0.01f + item.normalized_value * 19.99f;
          processor_.set_lfo_generator(lane, next);
          request_repaint();
        });
    // The menu reserves a fixed value column to the right of the track;
    // "20.00 Hz" overran it and sat on the thumb. Keep the label to seven
    // characters: 20 Hz, 2.5 Hz, 0.25 Hz.
    std::ostringstream rate_text;
    rate_text.setf(std::ios::fixed);
    rate_text.precision(config.rate_hz >= 9.995f ? 0 : config.rate_hz >= 0.995f ? 1 : 2);
    rate_text << config.rate_hz << " Hz";
    rate.value_label = rate_text.str();
    items.push_back(std::move(rate));
    auto depth = Item::make_slider(
        32, "Depth", processor_.lfo_target_depth(session->target, lane), 0.01f,
        [alive, this, lane, target = session->target](const Item &item) {
          if (alive.expired())
            return;
          processor_.set_lfo_target_depth(target, lane, item.normalized_value);
          request_repaint();
        });
    depth.value_label = std::to_string(static_cast<int>(std::lround(processor_.lfo_target_depth(session->target, lane) * 100.0f))) + "%";
    items.push_back(std::move(depth));
    items.push_back(Item::make_separator());
    const auto add_target = [&](pulp::state::ParamID id, std::size_t target_lane) {
      items.push_back(Item::make_toggle(
          100 + static_cast<int>(target_lane * 100 + id),
          "LFO " + std::to_string(target_lane + 1) + " -> " + label_for(id),
          processor_.lfo_target_enabled(id, target_lane),
          [alive, this, id, target_lane](const Item &item) {
            if (alive.expired())
              return;
            processor_.set_lfo_target_enabled(id, target_lane, item.checked);
            request_repaint();
          }));
    };
    // Opening another control always starts focused, even when an earlier
    // popup had expanded All targets. Enabling an LFO never expands it.
    add_target(session->target, 0);
    add_target(session->target, 1);
    items.push_back(Item::make_toggle(
        40, "All targets…", session->all_targets,
        [alive, session, refresh](const Item &item) {
          if (alive.expired())
            return;
          session->all_targets = item.checked;
          refresh();
        }));
    if (session->all_targets) {
      items.push_back(Item::make_header("LFO " + std::to_string(lane + 1) + " TARGETS"));
      for (pulp::state::ParamID id = kFirstModulatableParam;
           id <= kLastModulatableParam; ++id)
        if (id != session->target)
          add_target(id, lane);
    }
    // The "edit lane" rows select which lane the controls below edit; the
    // SDK paints a selecting toggle as a tab rather than a switch.
    const auto mark_tab = [](auto &item) {
      if constexpr (requires { item.tab; }) {
        if (item.label.rfind("EDIT LFO ", 0) == 0)
          item.tab = true;
      }
    };
    for (auto &item : items)
      mark_tab(item);
    return items;
  }

  struct Placement {
    pulp::state::ParamID id;
    const char *name;
    float x;
    float y;
    float r;
  };

  static void paint_scaffold_labels(editor_canvas::Canvas &canvas, float width,
                                    float height) {
    // SvgImage intentionally keeps the fallback asset free of runtime
    // font dependencies. Paint its labels through the native canvas so
    // the clean-room scaffold remains legible in screenshots and hosts;
    // rights-gated authoring SVGs are passed through without overlays.
    const float sx = width / 200.693f;
    const float sy = height / 364.252f;
    const float scale = std::min(sx, sy);
    const auto label = [&canvas, sx, sy,
                        scale](const char *value, float x, float y, float size,
                               editor_canvas::Color color,
                               editor_canvas::TextAlign align =
                                   editor_canvas::TextAlign::center,
                               int weight = 500) {
      canvas.set_font_full("Roboto Mono", size * scale, weight, 0,
                           size > 4.0f ? 0.8f * scale : 0.55f * scale);
      canvas.set_text_align(align);
      canvas.set_fill_color(color);
      canvas.fill_text(value, x * sx, y * sy);
    };
    const auto ink = editor_canvas::Color::rgba8(32, 35, 38);
    const auto accent = editor_canvas::Color::rgba8(51, 75, 85);
    const auto muted = editor_canvas::Color::rgba8(101, 112, 120);
    label("BEADSY", 100.3465f, 17.0f, 8.0f, ink,
          editor_canvas::TextAlign::center, 700);
    label("MIDI GRAIN SYNTH", 100.3465f, 25.0f, 3.1f, accent);
    label("GRAIN", 100.3465f, 46.0f, 3.2f, accent,
          editor_canvas::TextAlign::center, 700);
    // Top controls retain the original panel's visual hierarchy while
    // remaining Beadsy's independently authored labels and typography.
    label("FREEZE", 24.5f, 63.0f, 5.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("SEED", 176.2f, 63.0f, 5.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("DENSITY", 100.1f, 100.0f, 6.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("TIME", 32.6f, 142.0f, 6.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("PITCH", 164.8f, 142.0f, 6.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("SIZE", 68.5f, 201.0f, 6.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("SHAPE", 131.7f, 201.0f, 6.0f, ink, editor_canvas::TextAlign::center,
          700);
    label("MIX / MOTION", 100.3465f, 217.0f, 3.2f, accent,
          editor_canvas::TextAlign::center, 700);
    label("PARAMETER CONTROLS", 100.3465f, 245.0f, 3.0f, muted);
    label("48 KHZ  •  MONO VOICE  •  MIDI", 100.3465f, 344.0f, 3.0f, accent);
    label("INDEPENDENT PRODUCT SCAFFOLD", 100.3465f, 353.0f, 2.5f, muted);
  }

  static void paint_attenurandomizer_labels(editor_canvas::Canvas &canvas,
                                             float content_x, float content_y,
                                             float panel_sx, float panel_sy) {
    const float scale = std::min(panel_sx, panel_sy);
    const auto ink = editor_canvas::Color::rgba8(32, 35, 38);
    // The four trim centers are only 11.45 panel units apart. Use a compact
    // face and tight tracking so the labels remain distinct at the 240 px
    // reference width while still reading clearly in a larger host window.
    canvas.set_font_full("Roboto Mono", 2.1f * scale, 700, 0,
                         0.20f * scale);
    canvas.set_text_align(editor_canvas::TextAlign::center);
    canvas.set_fill_color(ink);
    // Baseline y=29 leaves a small gap below each dotted guide while keeping
    // the text above the reclaimed source/menu strip.
    for (const auto &[name, x] : std::array{
             std::pair<const char *, float>{"TIME", 18.249f},
             std::pair<const char *, float>{"SIZE", 29.69f},
             std::pair<const char *, float>{"SHAPE", 41.12f},
             std::pair<const char *, float>{"PITCH", 52.55f}}) {
      canvas.fill_text(name, content_x + x * panel_sx,
                       content_y + (128.5f - 29.0f) * panel_sy);
    }
  }

  void advance_display_modulation() {
    processor_.advance_display_modulation(
        std::chrono::duration<double>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
  }

#if defined(BEADSY_VELLUM_EDITOR)
  using ParameterListener = ::vellum::value::Subscription;

  ::vellum::value::ParamHandle param_handle(pulp::state::ParamID id) const {
    return env_.params.resolve(std::to_string(id));
  }
#else
  using ParameterListener = pulp::state::ListenerToken;
#endif

  float parameter_value(pulp::state::ParamID id) const {
#if defined(BEADSY_VELLUM_EDITOR)
    const auto handle = param_handle(id);
    return static_cast<float>(env_.params.plain(handle, env_.params.normalized(handle)));
#else
    return store_.get_value(id);
#endif
  }

  void set_parameter(pulp::state::ParamID id, float value) {
#if defined(BEADSY_VELLUM_EDITOR)
    const auto handle = param_handle(id);
    env_.params.set_normalized(handle, env_.params.normalized_from_plain(handle, value));
#else
    store_.set_value(id, value);
#endif
  }

  void begin_parameter(pulp::state::ParamID id) {
#if defined(BEADSY_VELLUM_EDITOR)
    env_.params.begin(param_handle(id));
#else
    store_.begin_gesture(id);
#endif
  }

  void end_parameter(pulp::state::ParamID id) {
#if defined(BEADSY_VELLUM_EDITOR)
    env_.params.end(param_handle(id));
#else
    store_.end_gesture(id);
#endif
  }

  ParameterListener watch_parameter(pulp::state::ParamID id,
                                    std::function<void(float)> on_change) {
#if defined(BEADSY_VELLUM_EDITOR)
    const auto handle = param_handle(id);
    return ::vellum::value::watch(env_.params, handle,
        [this, handle, fn = std::move(on_change)](double normalized) {
          fn(static_cast<float>(env_.params.plain(handle, normalized)));
        });
#else
    return store_.add_listener(
        [id, fn = std::move(on_change)](pulp::state::ParamID changed, float value) {
          if (id == changed)
            fn(value);
        },
        pulp::state::ListenerThread::Main,
        pulp::state::ListenerRestoreBehavior::Reconcile);
#endif
  }

  void build_controls() {
    constexpr Placement placements[] = {
        {kDensity, "Density", 35.316f, 104.4f, 9.25f},
        // Time and Pitch sit on the artwork's ring centres (Pitch's pointer
        // on its 12 o'clock mark); both caps were a third of a millimetre low.
        {kTime, "Time", 11.490f, 90.44f, 9.25f},
        {kPitch, "Pitch", 59.03f, 90.44f, 9.25f},
        {kSize, "Size", 24.163f, 67.9f, 7.2f},
        {kShape, "Shape", 46.468f, 67.9f, 7.2f},
        // The three utility caps centre on their cyan, orange and magenta
        // bodies; the four trims centre on the dashed guides above and
        // below them, Time being the reference that already matched.
        {kFeedback, "Feedback", 6.76f, 67.9f, 3.0f},
        {kDryWet, "Dry Wet", 64.0f, 67.9f, 3.0f},
        {kReverb, "Reverb", 64.0f, 51.7f, 3.0f},
        {kTimeAmount, "Time CV Amount", 18.249f, 47.9f, 3.0f},
        {kSizeAmount, "Size CV Amount", 29.69f, 47.9f, 3.0f},
        {kShapeAmount, "Shape CV Amount", 41.12f, 47.9f, 3.0f},
        {kPitchAmount, "Pitch CV Amount", 52.55f, 47.9f, 3.0f},
    };
    for (const auto &p : placements) {
      const float diameter = p.r * 2.0f;
      auto knob = std::make_unique<detail::PanelKnob>(p.name, diameter);
      auto *raw = knob.get();
      // The rendered utility cap is intentionally slightly larger than its
      // mapped DXF diameter. Give the native hit region the same small margin
      // so a click on the cap edge still begins the normal Knob gesture.
      raw->set_hit_slop(std::max(1.0f, diameter * 0.10f));
      if (std::string_view(p.name) == "Feedback")
        raw->set_accent(editor_canvas::Color::rgba8(24, 165, 175));
      else if (std::string_view(p.name) == "Dry Wet")
        raw->set_accent(editor_canvas::Color::rgba8(234, 166, 27));
      else if (std::string_view(p.name) == "Reverb")
        raw->set_accent(editor_canvas::Color::rgba8(211, 59, 97));
      raw->set_z_index(10);
      if (p.id != 0) {
        raw->set_modulation_indicator(
            [this, id = p.id] {
              return processor_.lfo(id, 0).enabled || processor_.lfo(id, 1).enabled;
            });
        raw->set_modulation_phase(
            [this, id = p.id] {
              const auto first = processor_.lfo(id, 0);
              const auto second = processor_.lfo(id, 1);
              return first.enabled ? first.phase : second.phase;
            });
        raw->on_context_menu = [this, raw, id = p.id](editor_view::Point position) {
          // PanelKnob receives the secondary-click point in its own local
          // coordinates. The shared menu factory expects an editor-local
          // anchor, so translate through the knob's authored bounds before
          // converting to the host root.
          const auto knob_bounds = raw->bounds();
          show_modulation_context_menu(
              id, {knob_bounds.x + position.x, knob_bounds.y + position.y});
        };
      } else {
        // Geometry-only controls remain visible for layout inspection,
        // but must not look or behave like guessed parameters. Keep
        // them explicitly disabled until an authoritative semantic
        // mapping is available from the source artwork/documentation.
        raw->set_enabled(false);
        // The accessibility bridge consumes the ARIA-compatible
        // boolean token, while the reason belongs in the label.
        raw->set_access_disabled("true");
        raw->set_access_label(std::string(p.name) +
                              " (Provisional control mapping)");
      }
      add_child(std::move(knob));
      if (p.id != 0) {
#if defined(BEADSY_VELLUM_EDITOR)
        bindings_.push_back(editor_view::bind_parameter(*raw, env_.params, param_handle(p.id)));
#else
        bindings_.push_back(editor_view::bind_parameter(*raw, store_, p.id));
#endif
      }
      controls_.push_back({p.id, raw, p.x, p.y, p.r});
    }

    // Some AUv2 bridges deliver a secondary click to the editor container
    // instead of the child knob. Resolve that editor-local point against the
    // same native control bounds and open the identical Spectr-style menu.
    on_context_menu = [this](editor_view::Point position) {
      for (const auto &control : controls_) {
        if (!control.knob || control.id == 0)
          continue;
        const auto bounds = control.knob->bounds();
        if (position.x >= bounds.x && position.x <= bounds.x + bounds.width &&
            position.y >= bounds.y && position.y <= bounds.y + bounds.height) {
          show_modulation_context_menu(control.id, position);
          return;
        }
      }
      const auto button_target = [&](editor_view::View *button,
                                     pulp::state::ParamID id) {
        if (!button)
          return false;
        const auto bounds = button->bounds();
        if (position.x < bounds.x || position.x > bounds.x + bounds.width ||
            position.y < bounds.y || position.y > bounds.y + bounds.height)
          return false;
        show_modulation_context_menu(id, position);
        return true;
      };
      if (button_target(seed_mode_, kSeedMode) ||
          button_target(freeze_mode_, kFreeze) ||
          button_target(push_button_, kQuality) ||
          button_target(assign_button_, kFeedback))
        return;
#if defined(BEADSY_LAB_VARIANT)
      show_panel_menu(position);
#endif
    };

    // Keep the Seed control after the mapped geometry so existing panel
    // child ordering remains stable for hosts and screenshot probes.
    auto seed = std::make_unique<SeedModeControl>();
    seed_mode_ = seed.get();
    seed_mode_->set_display_value_provider([this] {
      return effective_display_value(kSeedMode);
    });
    seed_mode_->set_z_index(100);
    seed_mode_->set_mode(
        static_cast<int>(std::lround(parameter_value(kSeedMode))));
    seed_mode_->set_on_press([this] {
      // A mouse is not a panel button: a tap toggles the latch like FREEZE
      // (the module needs a four-second hold for that), while a longer hold
      // keeps the module's burst: grains play while held, then the latch
      // state from before the press comes back.
      seed_ignore_release_ = false;
      seed_latched_before_press_ =
          std::lround(parameter_value(kSeedMode)) == 2;
      begin_parameter(kSeedMode);
      set_parameter(kSeedMode, 1.0f);
    });
    seed_mode_->set_on_release([this](double held_seconds) {
      if (!seed_ignore_release_) {
        const bool tap = held_seconds < SeedModeControl::kTapSeconds;
        const bool latched = tap ? !seed_latched_before_press_ : seed_latched_before_press_;
        set_parameter(kSeedMode, latched ? 2.0f : 0.0f);
      }
      end_parameter(kSeedMode);
    });
    seed_mode_->set_on_context_menu([this](editor_view::Point position) {
      const auto b = seed_mode_->bounds();
      show_modulation_context_menu(kSeedMode, {b.x + position.x, b.y + position.y});
    });
    seed_mode_->on_context_menu = [this](editor_view::Point position) {
      const auto b = seed_mode_->bounds();
      show_modulation_context_menu(kSeedMode, {b.x + position.x, b.y + position.y});
    };
    seed_mode_binding_ = watch_parameter(kSeedMode, [this](float) {
      if (seed_mode_)
        seed_mode_->set_mode(static_cast<int>(std::lround(parameter_value(kSeedMode))));
    });
    add_child(std::move(seed));

    auto freeze = std::make_unique<FreezeControl>();
    freeze_mode_ = freeze.get();
    freeze_mode_->set_display_value_provider([this] {
      return effective_display_value(kFreeze);
    });
    freeze_mode_->set_z_index(100);
    freeze_mode_->set_pressed(parameter_value(kFreeze) >= 0.5f);
    freeze_mode_->set_on_press([this] {
      // FREEZE while SEED is held latches SEED and does not freeze, as on
      // the hardware; the SEED release then only ends the gesture.
      if (seed_mode_ && seed_mode_->held()) {
        set_parameter(kSeedMode, 2.0f);
        seed_ignore_release_ = true;
        return;
      }
      begin_parameter(kFreeze);
      set_parameter(kFreeze, parameter_value(kFreeze) >= 0.5f ? 0.0f : 1.0f);
      end_parameter(kFreeze);
    });
    freeze_mode_->set_on_context_menu([this](editor_view::Point position) {
      const auto b = freeze_mode_->bounds();
      show_modulation_context_menu(kFreeze, {b.x + position.x, b.y + position.y});
    });
    freeze_mode_->on_context_menu = [this](editor_view::Point position) {
      const auto b = freeze_mode_->bounds();
      show_modulation_context_menu(kFreeze, {b.x + position.x, b.y + position.y});
    };
    freeze_mode_binding_ = watch_parameter(kFreeze, [this](float value) {
      if (freeze_mode_)
        freeze_mode_->set_pressed(value >= 0.5f);
    });
    add_child(std::move(freeze));

    auto push = std::make_unique<PushButtonControl>();
    push_button_ = push.get();
    push_button_->set_display_value_provider([this] {
      return effective_display_value(kQuality);
    });
    push_button_->set_z_index(100);
    push_button_->set_quality(static_cast<int>(std::lround(
        parameter_value(kQuality))));
    push_button_->set_on_press([this] {
      const int next =
          (std::clamp(static_cast<int>(std::lround(parameter_value(kQuality))),
                      0, 3) + 1) % 4;
      begin_parameter(kQuality);
      set_parameter(kQuality, static_cast<float>(next));
      end_parameter(kQuality);
    });
    push_button_->set_on_context_menu([this](editor_view::Point position) {
      const auto b = push_button_->bounds();
      show_modulation_context_menu(kQuality, {b.x + position.x, b.y + position.y});
    });
    push_button_->on_context_menu = [this](editor_view::Point position) {
      const auto b = push_button_->bounds();
      show_modulation_context_menu(kQuality, {b.x + position.x, b.y + position.y});
    };
    quality_binding_ = watch_parameter(kQuality, [this](float value) {
      const int quality = static_cast<int>(std::lround(value));
      if (push_button_)
        push_button_->set_quality(quality);
      if (center_indicators_)
        center_indicators_->set_quality(quality);
    });
    add_child(std::move(push));

    auto assign = std::make_unique<AssignButtonControl>();
    assign_button_ = assign.get();
    assign_button_->set_z_index(100);
    assign_button_->set_on_context_menu([this](editor_view::Point position) {
      const auto b = assign_button_->bounds();
      show_modulation_context_menu(kFeedback, {b.x + position.x, b.y + position.y});
    });
    add_child(std::move(assign));

    auto indicators = std::make_unique<CenterIndicators>();
    center_indicators_ = indicators.get();
    center_indicators_->set_quality(
        static_cast<int>(std::lround(parameter_value(kQuality))));
    add_child(std::move(indicators));

    auto mode = std::make_unique<ModeControl>();
    source_mode_ = mode.get();
    source_mode_->set_mode(
        static_cast<int>(std::lround(parameter_value(kMode))));
    source_mode_->set_on_mode_change([this](int next) {
      begin_parameter(kMode);
      set_parameter(kMode, static_cast<float>(next));
      end_parameter(kMode);
#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
      if (route_picker_left_)
        route_picker_left_->set_source_mode(next);
      if (route_picker_right_)
        route_picker_right_->set_source_mode(next);
#endif
      // Keep the legacy bus parameter coherent for old hosts/states;
      // the visible source control is now the single semantic choice.
      if (next >= 1) {
        begin_parameter(kInputSource);
        set_parameter(kInputSource, next == 2 ? 1.0f : 0.0f);
        end_parameter(kInputSource);
      }
    });
    source_mode_binding_ = watch_parameter(kMode, [this](float value) {
      if (!source_mode_)
        return;
      const auto mode = static_cast<int>(std::lround(value));
      source_mode_->set_mode(mode);
#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
      if (route_picker_left_)
        route_picker_left_->set_source_mode(mode);
      if (route_picker_right_)
        route_picker_right_->set_source_mode(mode);
#endif
    });
    add_child(std::move(mode));
#if !defined(BEADSY_SHOW_ROUTING_CONTROLS)
    // Source selection remains a real, automatable parameter for hosts, but
    // its project/track menu is host-owned. Product editors therefore omit
    // this single-choice/inert widget and reclaim the lower bay for the
    // controls that are actually actionable in the plug-in UI.
    source_mode_->set_visible(false);
#endif

#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
    auto route_picker_left = std::make_unique<AudioRoutePicker>(0, 0);
    route_picker_left_ = route_picker_left.get();
    route_picker_left_->set_access_label("Input L: host-owned routing menu");
    route_picker_left_->set_on_channel_route_connected(
        [this](std::size_t, std::size_t channel, std::string_view stable_id) {
          processor_.set_route_identity(channel, stable_id);
        });
    route_picker_left_->set_source_mode(
        static_cast<int>(std::lround(parameter_value(kMode))));
    add_child(std::move(route_picker_left));
    auto route_picker_right = std::make_unique<AudioRoutePicker>(0, 1);
    route_picker_right_ = route_picker_right.get();
    route_picker_right_->set_access_label("Input R: host-owned routing menu");
    route_picker_right_->set_on_channel_route_connected(
        [this](std::size_t, std::size_t channel, std::string_view stable_id) {
          processor_.set_route_identity(channel, stable_id);
        });
    route_picker_right_->set_source_mode(
        static_cast<int>(std::lround(parameter_value(kMode))));
    add_child(std::move(route_picker_right));
#else
    // Older SDKs can still show the complete stereo routing UX while the
    // host catalog capability is being adopted. These selectors are upgraded
    // in-place by the catalog-backed implementation when available.
    auto route_left = std::make_unique<editor_view::ComboBox>();
    route_picker_left_fallback_ = route_left.get();
    route_picker_left_fallback_->set_id("beadsy-audio-route-left");
    route_picker_left_fallback_->set_access_label("Input L: host routing menu");
    route_picker_left_fallback_->set_items({"L IN"});
    route_picker_left_fallback_->set_selected_silent(0);
    route_picker_left_fallback_->set_visible(false);
    add_child(std::move(route_left));
    auto route_right = std::make_unique<editor_view::ComboBox>();
    route_picker_right_fallback_ = route_right.get();
    route_picker_right_fallback_->set_id("beadsy-audio-route-right");
    route_picker_right_fallback_->set_access_label("Input R: host routing menu");
    route_picker_right_fallback_->set_items({"R IN"});
    route_picker_right_fallback_->set_selected_silent(0);
    route_picker_right_fallback_->set_visible(false);
    add_child(std::move(route_right));
#endif

#if defined(BEADSY_LAB_VARIANT)
    {
      auto help = std::make_unique<HelpButton>();
      help_button_ = help.get();
      help_button_->set_overlay_trigger(true);
      help_button_->on_press = [this] { show_help(); };
      add_child(std::move(help));
      auto chip = std::make_unique<SourceChip>();
      source_chip_ = chip.get();
      source_chip_->set_overlay_trigger(true);
      source_chip_->label_provider = [this] {
        return std::string(source_chip_label(source_mode()));
      };
      source_chip_->on_press = [this](editor_view::Point) {
        const auto b = source_chip_->bounds();
        show_panel_menu({b.x, b.y});
      };
      add_child(std::move(chip));
    }
#endif
#if defined(BEADSY_VELLUM_EDITOR)
    auto grip = std::make_unique<ResizeGrip>(env_);
#else
    auto grip = std::make_unique<ResizeGrip>(processor_);
#endif
    resize_grip_ = grip.get();
    add_child(std::move(grip));
  }

  void layout_controls() {
    const float width =
        local_bounds().width > 1.0f ? local_bounds().width : 201.0f;
    const float height =
        local_bounds().height > 1.0f ? local_bounds().height : 364.0f;
    // Use the same aspect-preserving content rect as paint(). A host resize
    // must never shear the authored panel or separate a symbol from the
    // control it annotates.
    const float unit = width / 70.8f;
    const float content_width = 70.8f * unit;
    const float content_height = 128.5f * unit;
    const float content_x = (width - content_width) * 0.5f;
    const float content_y = std::max(0.0f, (height - content_height) * 0.5f);
    const float sx = unit;
    const float sy = unit;
    // The native host uses Yoga for the final layout pass.  `set_bounds()`
    // updates the cached rectangle, but Yoga positions an absolute child from
    // its CSS edges (left/top), so a bounds-only placement is lost on the
    // first attached frame.  Keep both representations in sync.  This is the
    // root cause of the recurring host-only failure where the panel artwork is
    // upright but native controls collapse at the origin (and then appear
    // missing, flipped, or unresponsive after a resize).
    const auto place_absolute = [](editor_view::View *view, float x, float y,
                                   float w, float h) {
      if (!view)
        return;
      view->set_position(editor_view::View::Position::absolute);
      view->set_left(x);
      view->set_top(y);
      view->set_bounds({x, y, w, h});
    };
    for (const auto &c : controls_) {
      const float diameter = c.radius * 2.0f * std::min(sx, sy);
      const float x = content_x +
                      (c.x - detail::PanelKnob::kSourceXCorrectionMm) * sx -
                      diameter * 0.5f;
      const float y = content_y +
                      (128.5f -
                       (c.y - detail::PanelKnob::kSourceYCorrectionMm)) *
                          sy -
                      diameter * 0.5f;
      const float control_height = detail::PanelKnob::is_utility_diameter(diameter)
                                       ? diameter * 2.35f
                                       : diameter * 1.25f;
      place_absolute(c.knob, x, y, diameter, control_height);
      c.knob->flex().preferred_width = diameter;
      c.knob->flex().preferred_height = control_height;
    }
    if (seed_mode_) {
      const float width = 10.0f * std::min(sx, sy);
      const float height = 8.5f * std::min(sx, sy);
      const float x = content_x + 62.0f * sx - width * 0.5f;
      const float y = content_y + (128.5f - 110.5f) * sy - height * 0.5f;
      place_absolute(seed_mode_, x, y, width, height);
    }
    if (freeze_mode_) {
      const float width = 10.0f * std::min(sx, sy);
      const float height = 8.5f * std::min(sx, sy);
      const float x = content_x + 8.7f * sx - width * 0.5f;
      const float y = content_y + (128.5f - 110.5f) * sy - height * 0.5f;
      place_absolute(freeze_mode_, x, y, width, height);
    }
    if (push_button_) {
      const float unit = std::min(sx, sy);
      const float diameter = 7.0f * unit;
      // Recording quality selector [A], directly under DENSITY.
      const float x = content_x + 35.7f * sx - diameter * 0.5f;
      const float y = content_y + (128.5f - 83.24f) * sy - diameter * 0.5f;
      place_absolute(push_button_, x, y, diameter, diameter);
    }
    if (assign_button_) {
      const float unit = std::min(sx, sy);
      const float diameter = 7.0f * unit;
      // The authored dashed guide is centered at 7.1mm; keep the button
      // directly over that guide rather than over the old jack center.
      const float x = content_x + 7.1f * sx - diameter * 0.5f;
      const float y = content_y + (128.5f - 51.7f) * sy - diameter * 0.5f;
      place_absolute(assign_button_, x, y, diameter, diameter);
    }
    if (center_indicators_) {
      const float unit = std::min(sx, sy);
      // These two source markers are independent controls: a small LED at
      // roughly 81 pt and a larger outlined button at roughly 100 pt. Keep
      // their centers and vertical station tied to the panel artwork instead
      // of centering two equal dots in a generic box.
      const float w = 12.0f * unit;
      const float h = 8.0f * unit;
      const float x = content_x + 31.92f * sx - w * 0.5f;
      const float y = content_y + (128.5f - 83.24f) * sy - h * 0.5f;
      place_absolute(center_indicators_, x, y, w, h);
    }
    if (source_mode_) {
      const float unit = std::min(sx, sy);
      const float mode_width = 20.0f * unit;
      const float mode_height = 5.5f * unit;
      // Software source selection occupies the reclaimed lower jack area;
      // keep the original printed header unobstructed.
      const float x = content_x + 35.4f * sx - mode_width * 0.5f;
      const float y = content_y + (128.5f - 17.0f) * sy - mode_height * 0.5f;
      place_absolute(source_mode_, x, y, mode_width, mode_height);
    }
#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
    if (route_picker_left_ || route_picker_right_) {
      const float unit = std::min(sx, sy);
      const float route_width = 20.0f * unit;
      const float route_height = 5.5f * unit;
      const float y = content_y + (128.5f - 17.0f) * sy - route_height * 0.5f;
      if (route_picker_left_) {
        place_absolute(route_picker_left_,
                       content_x + 12.0f * sx - route_width * 0.5f, y, route_width,
                       route_height);
      }
      if (route_picker_right_) {
        place_absolute(route_picker_right_,
                       content_x + 58.8f * sx - route_width * 0.5f, y, route_width,
                       route_height);
      }
    }
#else
    if (route_picker_left_fallback_ || route_picker_right_fallback_) {
      const float unit = std::min(sx, sy);
      const float route_width = 20.0f * unit;
      const float route_height = 5.5f * unit;
      const float y = content_y + (128.5f - 17.0f) * sy - route_height * 0.5f;
      if (route_picker_left_fallback_) {
        place_absolute(route_picker_left_fallback_,
                       content_x + 12.0f * sx - route_width * 0.5f, y, route_width,
                       route_height);
      }
      if (route_picker_right_fallback_) {
        place_absolute(route_picker_right_fallback_,
                       content_x + 58.8f * sx - route_width * 0.5f, y, route_width,
                       route_height);
      }
    }
#endif
    if (resize_grip_) {
      const float grip = ResizeGrip::size_for_unit(std::min(sx, sy));
      place_absolute(resize_grip_, width - grip, height - grip, grip, grip);
    }
#if defined(BEADSY_LAB_VARIANT)
    {
      // The band between the divider and the window's bottom edge, beside the
      // grip: "?" at the divider's left edge, the Source chip centred.
      const float u = std::min(sx, sy);
      const float grip = ResizeGrip::size_for_unit(u);
      const float band_top = height - grip - 0.6f * u;
      const float band_height = grip + 0.6f * u;
      const float control_height = 4.4f * u;
      const float y = band_top + (band_height - control_height) * 0.5f;
      place_absolute(help_button_, content_x + 3.5f * sx, y, control_height,
                     control_height);
      const float chip_width = 31.0f * u;
      place_absolute(source_chip_, (width - chip_width) * 0.5f, y, chip_width,
                     control_height);
    }
#endif
  }

  struct Control {
    pulp::state::ParamID id;
    detail::PanelKnob *knob;
    float x;
    float y;
    float radius;
  };
  Beadsy &processor_;
  pulp::state::StateStore &store_;
#if defined(BEADSY_VELLUM_EDITOR)
  pulp::vellum::EditorEnv &env_;
#endif
  editor_canvas::SvgImage panel_;
#if defined(BEADSY_VELLUM_EDITOR)
  // The cached faceplate layer: one entry for the process, keyed by size and
  // device scale, so a reopened editor reuses it. The handle is only ever
  // checked with layer_valid() on the canvas painting now. Layer ids are
  // process-wide and never reused, so a handle sealed in another store (a GPU
  // window's own store, or a CPU store this canvas does not use) reads as not
  // valid and the faceplate is recorded again; it never resolves to other
  // pixels. Editors painting at different sizes in turn replace each other's
  // pending size, so neither records and both paint directly. Editors paint on
  // the main thread only, so it needs no lock.
  struct FaceplateKey {
    float width = 0.0f, height = 0.0f, scale_x = 0.0f, scale_y = 0.0f;
    bool operator==(const FaceplateKey &) const = default;
  };
  struct FaceplateCache {
    FaceplateKey key;
    editor_canvas::Canvas::LayerHandle layer;
    // The size and scale the previous miss painted directly.
    FaceplateKey pending;
  };
  static FaceplateCache &faceplate_cache() {
    assert(pthread_main_np() != 0);
    static FaceplateCache cache;
    return cache;
  }
#endif
  std::vector<Control> controls_;
  std::vector<editor_view::ParameterBinding> bindings_;
  SeedModeControl *seed_mode_ = nullptr;
  bool seed_ignore_release_ = false;
  bool seed_latched_before_press_ = false;
  ParameterListener seed_mode_binding_;
  FreezeControl *freeze_mode_ = nullptr;
  ParameterListener freeze_mode_binding_;
  PushButtonControl *push_button_ = nullptr;
  AssignButtonControl *assign_button_ = nullptr;
  ParameterListener quality_binding_;
  CenterIndicators *center_indicators_ = nullptr;
  ModeControl *source_mode_ = nullptr;
#if defined(BEADSY_HAS_AUDIO_ROUTE_CATALOG)
  AudioRoutePicker *route_picker_left_ = nullptr;
  AudioRoutePicker *route_picker_right_ = nullptr;
#else
  editor_view::ComboBox *route_picker_left_fallback_ = nullptr;
  editor_view::ComboBox *route_picker_right_fallback_ = nullptr;
#endif
  ResizeGrip *resize_grip_ = nullptr;
#if defined(BEADSY_LAB_VARIANT)
  HelpButton *help_button_ = nullptr;
  SourceChip *source_chip_ = nullptr;
  HelpPanel *help_panel_ = nullptr;
#endif
  std::uint64_t diag_paint_count_ = 0;
  ParameterListener source_mode_binding_;
  std::optional<pulp::state::ParamID> context_target_;
};

} // namespace beadsy

#endif // !PULP_HEADLESS
