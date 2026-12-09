#include "translate.hpp"

#include "emit/emit.hpp"
#include "emit/sites.hpp"
#include "larp/shader/spill.hpp"

namespace larp::app {

TranslationAnalysis analyze_translation(const shader::Container& container, const shader::NativeProgram& native) {
    namespace s = shader;
    TranslationAnalysis analysis{s::spill::build(native), {}, {}, {}, {}};
    if (!analysis.program) {
        return analysis;
    }
    auto& program = *analysis.program;
    if (auto substituted = s::emit::sites::substituted(container, native, program)) {
        program = std::move(*substituted);
    }

    auto& structured = analysis.structured.emplace(s::structure::structure(program));
    auto& resources = analysis.resources.emplace(
        s::resource::track(program, native.layout, native.stage, structured ? &*structured : nullptr));
    switch (native.stage) {
    case s::HwStage::Vs:
    case s::HwStage::Ps:
    case s::HwStage::Cs:
    case s::HwStage::Ms: {
        auto& io = analysis.io.emplace(s::io::raise(program, native));
        if (io && resources && structured) {
            analysis.emitted.emplace(s::emit::emit(container, native, program, *structured, *io, *resources));
        }
        break;
    }
    default:
        break;
    }
    return analysis;
}

} // namespace larp::app
