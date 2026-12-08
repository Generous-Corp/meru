#include <pulp-vellum/editor-packages/BeadsyVellumEditor.hpp>
#include <vellum/canvas/recording_canvas.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#import <Metal/Metal.h>

#include <cstdlib>
#include <fstream>
#include <string>
#include <optional>
#include <vector>

namespace {
using namespace beadsy;

// Writes a captured panel frame to $BEADSY_PANEL_CAPTURE_DIR/<name>.png when the
// variable is set, for comparing the panel across paint paths by eye.
void write_panel_capture(const char *name, const std::vector<uint8_t> &png) {
  const char *dir = std::getenv("BEADSY_PANEL_CAPTURE_DIR");
  if (dir == nullptr || png.empty())
    return;
  std::ofstream out(std::string(dir) + "/" + name + ".png", std::ios::binary);
  out.write(reinterpret_cast<const char *>(png.data()), static_cast<std::streamsize>(png.size()));
  REQUIRE(static_cast<bool>(out));
}

class TestContext final : public pulp::format::EditorContext {
public:
  explicit TestContext(pulp::format::ParamPort &port) : port_(port) {}
  pulp::format::ParamPort &params() override { return port_; }
  pulp::format::VisualPort *visuals() override { return nullptr; }
  bool request_resize(const pulp::format::EditorSize &size) override {
    requested_size = size;
    return true;
  }
  bool host_action(const pulp::format::HostActionRequest &) override { return false; }
  pulp::format::EditorHostKind host_kind() const override {
    return pulp::format::EditorHostKind::plugin;
  }

  std::optional<pulp::format::EditorSize> requested_size;

private:
  pulp::format::ParamPort &port_;
};

struct Harness {
  pulp::state::StateStore state;
  Beadsy processor;
  pulp::format::StateStoreParamPort port;
  TestContext context{port};
  pulp::vellum::ParamPortModel model{port};
  pulp::vellum::EditorEnv env{context, model};

  Harness() : port(define_parameters()) {}

private:
  pulp::state::StateStore &define_parameters() {
    processor.set_state_store(&state);
    processor.define_parameters(state);
    return state;
  }
};
} // namespace

TEST_CASE("Meru Vellum controls follow host values and edit through the parameter port") {
  Harness h;
  BeadsyEditor root(h.env, h.processor);
  const auto hints = root.editor_view_size();
  root.set_bounds({0, 0, static_cast<float>(hints.design_width),
                         static_cast<float>(hints.design_height)});
  root.layout_children();

  auto *density = dynamic_cast<beadsy::detail::PanelKnob *>(root.child_at(0));
  REQUIRE(density != nullptr);
  h.state.set_value(beadsy::kDensity, 0.75f);
  h.state.set_value(beadsy::kMode, 1.0f);
  h.state.pump_listeners();
  CHECK(density->value() == Catch::Approx(0.75f));
  CHECK(root.source_mode_control()->mode() == 1);

  h.state.set_display_modulation(beadsy::kDensity, 0.9f);
  root.editor_idle();
  CHECK(density->modulated_display_value() == Catch::Approx(0.9f));
  CHECK(density->value() == Catch::Approx(0.75f));
  h.state.clear_display_modulation(beadsy::kDensity);
  root.editor_idle();
  CHECK(density->modulated_display_value() == Catch::Approx(0.75f));

  const auto bounds = density->bounds();
  const editor_view::Point center{bounds.x + bounds.width * 0.5f,
                                  bounds.y + bounds.height * 0.5f};
  root.simulate_drag(center, {center.x, center.y + 20.0f}, 3);
  CHECK(h.port.get(beadsy::kDensity) < 0.75f);

  SeedModeControl *seed = nullptr;
  for (std::size_t i = 0; i < root.child_count() && !seed; ++i)
    seed = dynamic_cast<SeedModeControl *>(root.child_at(i));
  REQUIRE(seed != nullptr);
  double now = 100.0;
  seed->set_clock([&] { return now; });
  const auto before = h.port.get(beadsy::kSeedMode);
  seed->on_mouse_down({});
  CHECK(h.port.open_gestures(beadsy::kSeedMode) == 1);
  CHECK(h.port.get(beadsy::kSeedMode) == 1.0f);
  now += 1.0;
  seed->on_mouse_up({});
  CHECK(h.port.open_gestures(beadsy::kSeedMode) == 0);
  CHECK(h.port.get(beadsy::kSeedMode) == before);

  ResizeGrip *grip = nullptr;
  for (std::size_t i = 0; i < root.child_count() && !grip; ++i)
    grip = dynamic_cast<ResizeGrip *>(root.child_at(i));
  REQUIRE(grip != nullptr);
  editor_view::MouseEvent mouse{};
  mouse.phase = editor_view::MousePhase::press;
  grip->on_mouse_event(mouse);
  mouse.phase = editor_view::MousePhase::drag;
  mouse.window_position.x = 50;
  grip->on_mouse_event(mouse);
  REQUIRE(h.context.requested_size.has_value());
  CHECK(h.context.requested_size->width == 400);
  CHECK(h.context.requested_size->height ==
        static_cast<std::uint32_t>(std::lround(400.0 / beadsy::kPanelAspectRatio)));
  mouse.phase = editor_view::MousePhase::release;
  grip->on_mouse_event(mouse);
}

TEST_CASE("Meru Vellum route pickers connect each channel on the host catalog") {
  Harness h;
  pulp::host::MutableAudioRouteCatalog catalog;
  catalog.set_routes({
      {"track:left", "Left", pulp::host::AudioRouteKind::Track, 1, true},
      {"track:right", "Right", pulp::host::AudioRouteKind::Track, 2, true},
  });
  catalog.set_connect_channel_callback(
      [](const pulp::host::AudioRouteInfo &, std::size_t, std::size_t) { return true; });
  BeadsyEditor root(h.env, h.processor);
  root.set_audio_route_catalog(&catalog);
  auto *left = root.audio_route_picker();
  auto *right = root.audio_route_picker_right();
  REQUIRE(left != nullptr);
  REQUIRE(right != nullptr);
  CHECK_FALSE(left->enabled());
  CHECK_FALSE(right->enabled());

  h.state.set_value(beadsy::kMode, 2.0f);
  h.state.pump_listeners();
  REQUIRE(left->enabled());
  REQUIRE(right->enabled());
  CHECK(left->bus_index() == 1);
  CHECK(right->bus_index() == 1);
  left->set_selected(1);
  right->set_selected(2);
  CHECK(catalog.connected_route_channel(1, 0) == "track:left");
  CHECK(catalog.connected_route_channel(1, 1) == "track:right");
  CHECK(h.processor.route_identity(0) == "track:left");
  CHECK(h.processor.route_identity(1) == "track:right");
}

TEST_CASE("Meru Vellum package provides the authored panel size and aspect ratio") {
  Harness h;
  auto *factory = pulp::vellum::generated::BeadsyVellumEditor();
  auto editor = factory->create(h.processor, h.context, pulp::format::EditorRole::editor);
  REQUIRE(editor != nullptr);
  const auto hints = editor->size_hints();
  CHECK(hints.design_width == 350);
  CHECK(hints.design_height == 551);
  CHECK(hints.aspect_ratio == Catch::Approx(beadsy::kPanelAspectRatio));
  CHECK(editor->size().width == 350);
  CHECK(editor->size().height == 551);
  REQUIRE(editor->set_size({1000, 1000, 1.0}));
  CHECK(editor->size().width <= hints.max_width);
  CHECK(editor->size().height <= hints.max_height);
}

TEST_CASE("Meru Vellum panel produces a GPU frame", "[gpu]") {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    const bool metal_available = device != nil;
    [device release];
    if (!metal_available)
      SKIP("needs a GPU run by the lead");
  }

  Harness h;
  BeadsyEditor root(h.env, h.processor);
  const auto hints = root.editor_view_size();
  root.set_bounds({0, 0, static_cast<float>(hints.design_width),
                         static_cast<float>(hints.design_height)});
  root.layout_children();
  std::string error;
  REQUIRE(pulp::vellum::register_editor_dawn_bootstrap(h.processor.descriptor().bundle_id, &error));
  root.set_requires_gpu_host(true);
  editor_view::PluginViewHost::Options options;
  options.size = {hints.preferred_width, hints.preferred_height};
  options.use_gpu = true;
  auto host = editor_view::PluginViewHost::create(root, options);
  REQUIRE(host != nullptr);
  REQUIRE(host->is_gpu_backed());
  REQUIRE(host->present_first_frame());
  const auto png = host->capture_back_buffer_png();
  CHECK_FALSE(png.empty());
  write_panel_capture("vellum-gpu", png);
}

namespace {
// A plug-in view host that records the options the editor asked for. The
// test installs it through PluginViewHost::set_factory() and removes it again.
class OptionsRecordingHost final : public editor_view::PluginViewHost {
public:
  explicit OptionsRecordingHost(Size size) : size_(size) {}
  editor_view::NativeViewHandle native_handle() override { return this; }
  void attach_to_parent(editor_view::NativeViewHandle) override {}
  void detach() override {}
  void repaint() override {}
  void set_size(uint32_t width, uint32_t height) override { size_ = {width, height}; }
  Size get_size() const override { return size_; }

private:
  Size size_;
};
} // namespace

TEST_CASE("Meru's editor factory opens the editor on the CPU host by default") {
  std::optional<bool> use_gpu;
  std::optional<bool> root_requires_gpu;
  editor_view::PluginViewHost::set_factory(
      [&](editor_view::View &root, const editor_view::PluginViewHost::Options &options) {
        use_gpu = options.use_gpu;
        root_requires_gpu = root.requires_gpu_host();
        return std::make_unique<OptionsRecordingHost>(options.size);
      });
  struct ClearFactory {
    ~ClearFactory() { editor_view::PluginViewHost::clear_factory(); }
  } clear_factory;
  Harness h;
  // The generated package factory a shipped plug-in uses, with a plain plug-in
  // host context: no offscreen or other host extension.
  auto *factory = pulp::vellum::generated::BeadsyVellumEditor();
  auto editor = factory->create(h.processor, h.context, pulp::format::EditorRole::editor);
  REQUIRE(editor != nullptr);
  REQUIRE(use_gpu.has_value());
  CHECK_FALSE(*use_gpu);
  CHECK_FALSE(*root_requires_gpu);
}

TEST_CASE("Meru Vellum panel paints on the CPU without a GPU device") {
  Harness h;
  BeadsyEditor root(h.env, h.processor);
  REQUIRE(BeadsyEditor::editor_paints_on_cpu());
  const auto hints = root.editor_view_size();
  root.set_bounds({0, 0, static_cast<float>(hints.design_width),
                         static_cast<float>(hints.design_height)});
  root.layout_children();
  editor_view::PluginViewHost::Options options;
  options.size = {hints.preferred_width, hints.preferred_height};
  options.use_gpu = false;
  auto host = editor_view::PluginViewHost::create(root, options);
  REQUIRE(host != nullptr);
  CHECK_FALSE(host->is_gpu_backed());
  // Whether a CPU host with no window presents here differs between Vellum
  // builds: one paints at once and returns true, another only marks itself
  // dirty for AppKit's display pass and returns false. Either way it must not
  // build a GPU stack, which is what this case checks.
  (void)host->present_first_frame();
  CHECK_FALSE(host->is_gpu_backed());
  const auto png = host->capture_back_buffer_png();
  write_panel_capture("vellum-cpu", png);
}

namespace {
// A recording canvas that keeps layers across frames, like the plug-in host's
// CPU canvas, and counts the layer calls the editor makes.
// - `fail_begin` makes begin_layer fail the way a canvas without an offscreen
//   does: it saves and clips, returns a null handle, and its end_layer
//   restores.
// - `fail_end` lets the layer open and record, then seals nothing, the way an
//   offscreen that cannot be snapshotted does.
struct LayerCountingCanvas final : ::vellum::canvas::RecordingCanvas {
  bool fail_begin = false;
  bool fail_end = false;
  int begins = 0, ends = 0, draws = 0;
  LayerHandle last_sealed;
  std::vector<bool> null_begins;
  bool supports(::vellum::canvas::CanvasCapability c) const override {
    return c == ::vellum::canvas::CanvasCapability::retained_layer_cache ||
           RecordingCanvas::supports(c);
  }
  LayerHandle begin_layer(::vellum::canvas::Rect2D bounds, bool cacheable) override {
    ++begins;
    null_begins.push_back(fail_begin);
    if (fail_begin) {
      save();
      clip_rect(bounds.x, bounds.y, bounds.width, bounds.height);
      return {};
    }
    return RecordingCanvas::begin_layer(bounds, cacheable);
  }
  LayerHandle end_layer() override {
    ++ends;
    const bool was_null = !null_begins.empty() && null_begins.back();
    if (!null_begins.empty())
      null_begins.pop_back();
    if (was_null) {
      restore();
      return {};
    }
    const auto sealed = RecordingCanvas::end_layer();
    if (fail_end)
      return {};
    last_sealed = sealed;
    return sealed;
  }
  void draw_layer(LayerHandle layer, float alpha, BlendMode mode) override {
    ++draws;
    RecordingCanvas::draw_layer(layer, alpha, mode);
  }
};

void size_root(BeadsyEditor &root, float width, float height) {
  root.set_bounds({0, 0, width, height});
  root.layout_children();
}

// Commands an ordinary canvas records for one frame of the editor's own paint.
size_t direct_paint_commands(Harness &h, float width, float height) {
  BeadsyEditor root(h.env, h.processor);
  size_root(root, width, height);
  ::vellum::canvas::RecordingCanvas plain;
  root.paint(plain);
  return plain.command_count();
}

// Paints one frame at a size no case uses, so each case starts with nothing
// cached and no size pending in the process-wide faceplate cache.
void forget_faceplate(Harness &h) {
  BeadsyEditor other(h.env, h.processor);
  size_root(other, 123, 456);
  LayerCountingCanvas scratch;
  other.paint(scratch);
}

// The first frame at a new size paints the faceplate directly; paint it on a
// scratch canvas so a case's own canvas sees only the frames after it.
void paint_first_frame(BeadsyEditor &root) {
  LayerCountingCanvas scratch;
  root.paint(scratch);
  CHECK(scratch.begins == 0);
}
} // namespace

TEST_CASE("Meru Vellum faceplate is recorded on the second frame at a size and drawn from its layer after") {
  Harness h;
  forget_faceplate(h);
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  LayerCountingCanvas canvas;
  // The first frame of an open paints directly: no recording on its path.
  root.paint(canvas);
  CHECK(canvas.begins == 0);
  CHECK(canvas.draws == 0);
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  CHECK(canvas.ends == 1);
  CHECK(canvas.draws == 1);
  root.paint(canvas);
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  CHECK(canvas.draws == 3);
}

TEST_CASE("Meru Vellum faceplate records no layer during a live resize") {
  Harness h;
  forget_faceplate(h);
  BeadsyEditor root(h.env, h.processor);
  LayerCountingCanvas canvas;
  for (int i = 0; i < 31; ++i) {
    size_root(root, 350.0f + 4.0f * static_cast<float>(i), 551.0f + 6.0f * static_cast<float>(i));
    root.paint(canvas);
  }
  CHECK(canvas.begins == 0);
  CHECK(canvas.draws == 0);
  // Once the size holds, the layer is recorded once.
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  CHECK(canvas.draws == 2);
}

TEST_CASE("Meru Vellum faceplate layer is reused by a reopened editor") {
  Harness h;
  forget_faceplate(h);
  LayerCountingCanvas canvas;
  {
    BeadsyEditor first(h.env, h.processor);
    size_root(first, 350, 551);
    first.paint(canvas);
    first.paint(canvas);
  }
  CHECK(canvas.begins == 1);
  BeadsyEditor reopened(h.env, h.processor);
  size_root(reopened, 350, 551);
  reopened.paint(canvas);
  // The reopened editor's first frame draws the cached layer.
  CHECK(canvas.begins == 1);
  CHECK(canvas.draws == 2);
}

TEST_CASE("Meru Vellum faceplate records again once a new size or scale holds") {
  Harness h;
  forget_faceplate(h);
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  LayerCountingCanvas canvas;
  root.paint(canvas);
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  size_root(root, 420, 661);
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  root.paint(canvas);
  CHECK(canvas.begins == 2);
  canvas.save();
  canvas.scale(2.0f, 2.0f);
  root.paint(canvas);
  CHECK(canvas.begins == 2);
  root.paint(canvas);
  canvas.restore();
  CHECK(canvas.begins == 3);
}

TEST_CASE("Meru Vellum faceplate records nothing while two sizes alternate") {
  Harness h;
  forget_faceplate(h);
  BeadsyEditor small(h.env, h.processor), large(h.env, h.processor);
  size_root(small, 350, 551);
  size_root(large, 420, 661);
  LayerCountingCanvas canvas;
  for (int i = 0; i < 4; ++i) {
    small.paint(canvas);
    large.paint(canvas);
  }
  // Each frame is a miss at a size other than the last miss's.
  CHECK(canvas.begins == 0);
  CHECK(canvas.draws == 0);
  large.paint(canvas);
  CHECK(canvas.begins == 1);
}

TEST_CASE("Meru Vellum faceplate records again after the canvas drops its layer") {
  Harness h;
  forget_faceplate(h);
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  LayerCountingCanvas canvas;
  root.paint(canvas);
  root.paint(canvas);
  REQUIRE(canvas.begins == 1);
  REQUIRE(canvas.layer_valid(canvas.last_sealed));
  // The canvas drops the layer, as a device loss or cache eviction would.
  canvas.invalidate_layer(canvas.last_sealed);
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  CHECK(canvas.draws == 1);
  root.paint(canvas);
  CHECK(canvas.begins == 2);
  CHECK(canvas.draws == 2);
}

TEST_CASE("Meru Vellum faceplate layer is never drawn on another canvas") {
  Harness h;
  forget_faceplate(h);
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  LayerCountingCanvas first, second;
  root.paint(first);
  root.paint(first);
  CHECK(first.begins == 1);
  root.paint(second);
  CHECK(second.draws == 0);
  root.paint(second);
  CHECK(second.begins == 1);
  CHECK(second.draws == 1);
}

TEST_CASE("Meru Vellum faceplate is painted directly, once, when a layer cannot open") {
  Harness h;
  forget_faceplate(h);
  const size_t direct = direct_paint_commands(h, 350, 551);
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  paint_first_frame(root);
  LayerCountingCanvas canvas;
  canvas.fail_begin = true;
  const int depth = canvas.save_count();
  root.paint(canvas);
  // The save and clip the null begin made are undone, so later painting runs
  // in the state it started in.
  CHECK(canvas.save_count() == depth);
  CHECK(canvas.begins == 1);
  // A null handle still pairs with end_layer, which restores what the base
  // canvas's begin_layer saved.
  CHECK(canvas.ends == 1);
  CHECK(canvas.draws == 0);
  // The null begin's save, clip and restore record three commands; nothing
  // else may differ from a direct paint.
  CHECK(canvas.command_count() -
            canvas.count(::vellum::canvas::DrawCommand::Type::invalidate_layer) ==
        direct + 3);
}

TEST_CASE("Meru Vellum faceplate is painted directly, once, when a layer cannot seal") {
  Harness h;
  forget_faceplate(h);
  const size_t direct = direct_paint_commands(h, 350, 551);
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  paint_first_frame(root);
  LayerCountingCanvas canvas;
  canvas.fail_end = true;
  root.paint(canvas);
  CHECK(canvas.begins == 1);
  CHECK(canvas.ends == 1);
  CHECK(canvas.draws == 0);
  // What reached the destination is everything recorded outside the layer:
  // the direct faceplate paint and the rest of the frame, exactly one direct
  // paint's worth. The faceplate drawn into the unsealed layer never reaches
  // it.
  const auto &cmds = canvas.commands();
  size_t opened = cmds.size(), closed = cmds.size();
  for (size_t i = 0; i < cmds.size(); ++i) {
    if (cmds[i].type == ::vellum::canvas::DrawCommand::Type::begin_layer && opened == cmds.size())
      opened = i;
    if (cmds[i].type == ::vellum::canvas::DrawCommand::Type::end_layer)
      closed = i;
  }
  REQUIRE(opened < closed);
  REQUIRE(closed < cmds.size());
  size_t retires = 0;
  for (size_t i = 0; i < opened; ++i)
    if (cmds[i].type == ::vellum::canvas::DrawCommand::Type::invalidate_layer)
      ++retires;
  CHECK(opened - retires + (cmds.size() - closed - 1) == direct);
  // Nothing was cached, so the next frame tries the layer again.
  canvas.fail_end = false;
  root.paint(canvas);
  CHECK(canvas.begins == 2);
  CHECK(canvas.draws == 1);
}

TEST_CASE("Meru Vellum faceplate is painted directly on a canvas without retained layers") {
  Harness h;
  BeadsyEditor root(h.env, h.processor);
  size_root(root, 350, 551);
  ::vellum::canvas::RecordingCanvas plain;
  root.paint(plain);
  CHECK(plain.count(::vellum::canvas::DrawCommand::Type::begin_layer) == 0);
  CHECK(plain.count(::vellum::canvas::DrawCommand::Type::draw_layer) == 0);
  CHECK(plain.command_count() > 100);
}
