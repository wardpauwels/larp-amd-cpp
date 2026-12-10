param(
    [Parameter(Mandatory)] [string] $Out
)
$ErrorActionPreference = 'Stop'
$root = Join-Path $PSScriptRoot '..\crates\larp-gpu'
$src = Join-Path $root 'src'

# Compile the production algorithms with their ordinary data structures and
# no profiling, without adding test exports to the Rust library.
function Section($File, $First, $After) {
    $source = [IO.File]::ReadAllText((Join-Path $src $File)).Replace("`r`n", "`n")
    $start = $source.IndexOf($First, [StringComparison]::Ordinal)
    if ($start -lt 0) { throw "Missing $First in $File" }
    $end = $source.IndexOf($After, $start + $First.Length, [StringComparison]::Ordinal)
    if ($end -lt 0) { throw "Missing $After in $File after $First" }
    $source.Substring($start, $end - $start).TrimEnd()
}

$descriptor = 'descriptor\host.rs'
$giveBack = Section $descriptor 'fn give_back<T>(' '#[cfg(test)]'
$take = Section $descriptor '    pub(crate) fn dynamic(' '    /// Where the'
$ranges = (Section 'regions.rs' 'struct RangeSet<' '/// Inline capacity').Replace('    #[cfg(feature = "diagnostics")]', '')
$heapOutside = Section 'heapfeed.rs' 'fn outside(' '/// These bytes of title memory'
$heapOwn = (Section 'heapfeed.rs' 'pub fn cards_own(' '/// The heap').Replace(
    'pub fn cards_own(ranges: &[(usize, usize)]) {',
    'fn cards_own(ranges: &[(usize, usize)]) -> Vec<(usize, usize)> {'
).Replace('feed().cards_own = joined;', 'joined')
$pager = Section 'pager.rs' 'fn longest_free(' 'struct State {'
$small = Section 'pager.rs' 'fn slots_for(' '/// In place of'
$budget = Section 'pager.rs' 'fn auto_stream_budget(' '/// The budget'
$states = Section 'host.rs' 'pub(crate) fn pc_state(' '/// The render target slots'
$barrierConstants = Section 'barriers.rs' 'pub(crate) const SYNC_NONE' '///'
$barriers = (Section 'barriers.rs' 'fn side(' '/// The texture barriers that take').Replace('crate::host::texture_state', 'texture_state')
$sparse = Section 'sparse.rs' 'fn round_up_to_chunk(' 'impl Sparse {'
$template = [IO.File]::ReadAllText((Join-Path $root 'examples\gpu-dump\bookkeeping.rs'))
$expanded = $template.Replace('// @descriptor-take@', $take).Replace('// @descriptor-give@', $giveBack).
    Replace('// @region-ranges@', $ranges).Replace('// @heap-ranges@', "$heapOutside`n$heapOwn").
    Replace('// @pager@', "$pager`n$small`n$budget").
    Replace('// @barriers@', "$states`n$barrierConstants`n$barriers").Replace('// @sparse@', $sparse)
[IO.File]::WriteAllText($Out, $expanded)
