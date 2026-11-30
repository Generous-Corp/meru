#pragma once

// Builds a Meru editor the way the shipping product does, for tests that
// drive the panel without a window. With BEADSY_VELLUM_EDITOR the editor is
// hosted through Pulp's Vellum editor environment; otherwise it comes from
// Processor::create_view().

#include "beadsy.hpp"
#include "beadsy_editor.hpp"

#if defined(BEADSY_VELLUM_EDITOR)
#include <pulp-vellum/editor-packages/BeadsyVellumEditor.hpp>
#include <vellum/view/overlay_dismissal.hpp>
#include <vellum/view/screenshot.hpp>
#else
#include <pulp/view/overlay_dismissal.hpp>
#include <pulp/view/screenshot.hpp>
#endif

#include <memory>

namespace beadsy::test {

#if defined(BEADSY_VELLUM_EDITOR)
class EditorContext final : public pulp::format::EditorContext {
public:
  explicit EditorContext(pulp::format::ParamPort &port) : port_(port) {}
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
#endif

/// A processor, its parameter store, and an editor over them.
struct EditorRig {
  pulp::state::StateStore store;
  Beadsy processor;
#if defined(BEADSY_VELLUM_EDITOR)
  pulp::format::StateStoreParamPort port;
  EditorContext context{port};
  pulp::vellum::ParamPortModel model{port};
  pulp::vellum::EditorEnv env{context, model};
#endif
  std::unique_ptr<editor_view::View> editor;

  EditorRig()
#if defined(BEADSY_VELLUM_EDITOR)
      : port(prepare())
#endif
  {
#if !defined(BEADSY_VELLUM_EDITOR)
    prepare();
    editor = processor.create_view();
#else
    editor = std::make_unique<BeadsyEditor>(env, processor);
#endif
  }

private:
  pulp::state::StateStore &prepare() {
    processor.set_state_store(&store);
    processor.define_parameters(store);
    return store;
  }
};

} // namespace beadsy::test
