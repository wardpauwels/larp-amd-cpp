#pragma once

#include <optional>

#include "emit/host_shader.hpp"
#include "larp/shader/dxbc.hpp"
#include "larp/shader/io.hpp"
#include "larp/shader/ir.hpp"
#include "larp/shader/resource.hpp"
#include "larp/shader/structure.hpp"

namespace larp::app {

// The batch translator needs the intermediate results even where a later
// stage fails. It reports resource, I/O and control-flow failures independently.
struct TranslationAnalysis {
    shader::Result<shader::ir::Program> program;
    std::optional<shader::Result<shader::structure::Structured>> structured;
    std::optional<shader::Result<shader::resource::Resources>> resources;
    std::optional<shader::Result<shader::io::Io>> io;
    std::optional<shader::Result<shader::emit::HostShader>> emitted;
};

// Analyze and emit one native program before shader replacements and host checks.
TranslationAnalysis analyze_translation(const shader::Container& container, const shader::NativeProgram& native);

} // namespace larp::app
