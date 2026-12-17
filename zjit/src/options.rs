//! Configurable options for ZJIT.

use std::{ffi::{CStr, CString}, fs::File, ptr::null};
use std::os::raw::{c_char, c_int, c_uint};
use crate::cruby::*;
use crate::stats::Counter;
use std::collections::HashSet;

/// Type of symbols to dump into /tmp/perf-{pid}.map
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum PerfMap {
    /// Dump one symbol per ISEQ
    ISEQ,
    /// Dump one symbol per HIR instruction
    HIR,
}

/// Default maximum number of compiled versions per ISEQ.
pub const DEFAULT_MAX_VERSIONS: usize = 4;

/// Default --zjit-num-profiles
const DEFAULT_NUM_PROFILES: NumProfiles = 5;
pub type NumProfiles = u16;

/// Minimum default --zjit-num-exits-until-invalidate.
const MIN_DEFAULT_NUM_EXITS_UNTIL_INVALIDATE: NumExits = 5;
pub type NumExits = u32;

/// Default --zjit-call-threshold. This should be large enough to avoid compiling
/// warmup code, but small enough to perform well on micro-benchmarks.
pub const DEFAULT_CALL_THRESHOLD: CallThreshold = 30;
pub type CallThreshold = u32;

/// Default --zjit-inline-threshold
/// TODO (nirvdrum 2026-06-25): 30 has proven to work well with ruby-bench, but we should finely
/// tune across more workloads.
pub const DEFAULT_INLINE_THRESHOLD: InlineThreshold = 30;
pub type InlineThreshold = usize;

/// Default --zjit-inline-budget
/// TODO (nirvdrum 2026-06-25): 200 has proven to strike a good balance between memory usage and
/// run time performance on ruby-bench, but we should finely tune across more workloads.
pub const DEFAULT_INLINE_BUDGET: InlineBudget = 200;
pub const INLINE_BUDGET_UNLIMITED: InlineBudget = 0;
pub type InlineBudget = usize;

/// Default --zjit-inline-max-iterations
pub const DEFAULT_INLINE_MAX_ITERATIONS: InlineDepth = 10;
/// Inlining nesting depth. Shared by `FrameState::depth` and the
/// `inline_max_iterations` cap: the inliner adds at most three levels per
/// fixed-point iteration (a method, a callee it passes a returning literal
/// block to, and that block), so the maximum reachable depth is three times
/// `inline_max_iterations`. A `usize` because depth is consumed as a JITFrame
/// stack-slot index and as a term in native stack size computations, where
/// every consumer is already `usize`.
pub type InlineDepth = usize;

/// Number of calls to start profiling YARV instructions.
/// They are profiled `rb_zjit_call_threshold - rb_zjit_profile_threshold` times,
/// which is equal to --zjit-num-profiles.
#[unsafe(no_mangle)]
#[allow(non_upper_case_globals)]
pub static mut rb_zjit_profile_threshold: CallThreshold = DEFAULT_CALL_THRESHOLD - DEFAULT_NUM_PROFILES as CallThreshold;

/// Number of calls to compile ISEQ with ZJIT at jit_compile() in vm.c.
/// --zjit-call-threshold=1 compiles on first execution without profiling information.
#[unsafe(no_mangle)]
#[allow(non_upper_case_globals)]
pub static mut rb_zjit_call_threshold: CallThreshold = DEFAULT_CALL_THRESHOLD;

/// Whether ZJIT statistics are enabled.
#[unsafe(no_mangle)]
#[allow(non_upper_case_globals)]
pub static mut rb_zjit_stats_p: bool = false;

/// ZJIT command-line options. This is set before rb_zjit_init() sets
/// ZJITState so that we can query some options while loading builtins.
pub static mut OPTIONS: Option<Options> = None;

#[derive(Clone, Debug)]
pub struct Options {
    /// Hard limit of the executable memory block to allocate in bytes.
    /// Note that the command line argument is expressed in MiB and not bytes.
    pub exec_mem_bytes: usize,

    /// Hard limit of ZJIT's total memory usage.
    /// Note that the command line argument is expressed in MiB and not bytes.
    pub mem_bytes: usize,

    /// Number of times YARV instructions should be profiled.
    pub num_profiles: NumProfiles,

    /// Number of recompile exits an ISEQ version can take before it is invalidated.
    /// See [`crate::codegen::exit_recompile`].
    pub num_exits_until_invalidate: NumExits,

    /// Enable ZJIT statistics
    pub stats: bool,

    /// Print stats on exit (when stats is also true)
    pub print_stats: bool,

    /// Print stats to file on exit (when stats is also true)
    pub print_stats_file: Option<std::path::PathBuf>,

    /// Enable debug logging
    pub debug: bool,

    // Whether to enable JIT at boot. This option prevents other
    // ZJIT tuning options from enabling ZJIT at boot.
    pub disable: bool,

    /// Turn off the HIR optimizer
    pub disable_hir_opt: bool,

    /// Dump initial High-level IR before optimization
    pub dump_hir_init: Option<DumpHIR>,

    /// Dump High-level IR after optimization, right before codegen.
    pub dump_hir_opt: Option<DumpHIR>,

    /// Dump High-level IR to the given file instead of stdout
    pub dump_hir_file: Option<std::path::PathBuf>,

    /// Dump High-level IR to the given file in Graphviz format after optimization
    pub dump_hir_graphviz: Option<std::path::PathBuf>,

    /// Dump High-level IR in Iongraph JSON format after optimization to /tmp/zjit-iongraph-{$PID}
    pub dump_hir_iongraph: bool,

    /// Add line number mappings to HIR.
    pub dump_hir_map: bool,

    /// Dump low-level IR
    pub dump_lir: Option<HashSet<DumpLIR>>,

    /// Dump all compiled machine code.
    pub dump_disasm: Option<DumpDisasm>,

    /// Trace and write side exit source maps to /tmp for stackprof.
    pub trace_side_exits: Option<TraceExits>,

    /// Frequency of tracing side exits.
    pub trace_side_exits_sample_interval: usize,

    /// Trace and write fallback source maps to /tmp for stackprof.
    pub trace_fallbacks: bool,

    /// Frequency of tracing fallbacks.
    pub trace_fallbacks_sample_interval: usize,

    /// Trace compilation phases as Perfetto duration events.
    pub trace_compiles: bool,

    /// Trace invalidation events as Perfetto duration events.
    pub trace_invalidation: bool,

    /// Dump code map to /tmp for performance profilers.
    pub perf: Option<PerfMap>,

    /// List of ISEQs that can be compiled, identified by their iseq_get_location()
    pub allowed_iseqs: Option<HashSet<String>>,

    /// Path to a file where compiled ISEQs will be saved.
    pub log_compiled_iseqs: Option<std::path::PathBuf>,

    /// Maximum number of versions per ISEQ
    pub max_versions: usize,

    /// Per-callee size threshold for inlining, measured as the callee's YARV bytecode size
    /// (see `get_iseq_encoded_size`). Callees larger than this are rejected by `should_inline`.
    /// 0 disables inlining entirely.
    ///
    /// Note: this is a different unit than `inline_budget`; see that field's doc comment.
    pub inline_threshold: InlineThreshold,

    /// Per-caller cumulative size budget for inlining, measured as the caller
    /// `Function::num_instructions` at the moment `should_inline` is consulted (during
    /// `inline_methods` inside the `optimize()` fixed-point loop). Once a caller has
    /// grown past this many HIR instructions, `should_inline` rejects further callees,
    /// bounding runaway code-size growth from depth-N inlining (and providing the
    /// optimization fixed-point loop's effective terminating condition).
    /// `INLINE_BUDGET_UNLIMITED` disables the budget.
    ///
    /// Note: this is a different unit than `inline_threshold` — that field is callee
    /// YARV bytecode words; this one is caller HIR instructions. They aren't directly comparable;
    /// YARV → HIR typically expands roughly 1-3x.
    pub inline_budget: InlineBudget,

    /// Set of qualified method names (e.g. `Class#method`, `Module::Class.method`) that
    /// `should_inline` will refuse to inline. Populated from `--zjit-inline-deny=…` as a
    /// comma-separated list. Used as a debugging/experimentation knob: callees on this
    /// list are rejected before any of the other `should_inline` checks run, so we can
    /// isolate the contribution of specific methods to the inliner's overall effect.
    /// Empty by default; matching uses the same string format produced by
    /// `qualified_method_name`. Only named methods are matched today; anonymous code
    /// (blocks, procs without a stable method binding) cannot be denied this way.
    pub inline_deny: HashSet<String>,

    /// Upper bound on how many times the `optimize` fixed-point loop will iterate
    /// before giving up. Each iteration runs `type_specialize` → `inline` →
    /// `inline_methods` → the rest of the HIR pipeline; in steady state the loop
    /// terminates as soon as an iteration fails to inline anything new. If the
    /// cap is hit while inlining is still ongoing, the optimizer runs one final
    /// specialization/cleanup round without `inline_methods`, so the callee HIR
    /// inserted by the last iteration does not keep unspecialized `Send`s. The
    /// cap exists to bound compile time when something pathological prevents the
    /// loop from reaching a fixed point.
    pub inline_max_iterations: InlineDepth,

    /// When true, put no code in exit trampolines to increment [`Counter::side_exit_count`].
    /// Ignored when `--zjit-stats` so full set of counters are available.
    pub no_exit_counting: bool,
}

impl Default for Options {
    fn default() -> Self {
        Options {
            exec_mem_bytes: 64 * 1024 * 1024,
            mem_bytes: 128 * 1024 * 1024,
            num_profiles: DEFAULT_NUM_PROFILES,
            num_exits_until_invalidate: default_num_exits_until_invalidate(DEFAULT_CALL_THRESHOLD),
            stats: false,
            print_stats: false,
            print_stats_file: None,
            debug: false,
            disable: false,
            disable_hir_opt: false,
            dump_hir_init: None,
            dump_hir_opt: None,
            dump_hir_file: None,
            dump_hir_graphviz: None,
            dump_hir_iongraph: false,
            dump_hir_map: false,
            dump_lir: None,
            dump_disasm: None,
            trace_side_exits: None,
            trace_side_exits_sample_interval: 0,
            trace_fallbacks: false,
            trace_fallbacks_sample_interval: 0,
            trace_compiles: false,
            trace_invalidation: false,
            perf: None,
            allowed_iseqs: None,
            log_compiled_iseqs: None,
            max_versions: DEFAULT_MAX_VERSIONS,
            inline_threshold: DEFAULT_INLINE_THRESHOLD,
            inline_budget: DEFAULT_INLINE_BUDGET as InlineBudget,
            inline_deny: HashSet::new(),
            inline_max_iterations: DEFAULT_INLINE_MAX_ITERATIONS,
            no_exit_counting: false,
        }
    }
}

/// `ruby --help` descriptions for user-facing options. Do not add options for ZJIT developers.
/// Note that --help allows only 80 chars per line, including indentation, and it also puts the
/// description in a separate line if the option name is too long.  80-char limit --> | (any character beyond this `|` column fails the test)
pub const ZJIT_OPTIONS: &[(&str, &str)] = &[
    ("--zjit-mem-size=num",
                     "Max amount of memory that ZJIT can use in MiB (default: 128)."),
    ("--zjit-call-threshold=num",
                     "Number of calls to trigger JIT (default: 30)."),
    ("--zjit-num-profiles=num",
                     "Number of profiled calls before JIT (default: 5)."),
    ("--zjit-stats-quiet",
                     "Collect ZJIT stats and suppress output."),
    ("--zjit-stats[=file]",
                     "Collect ZJIT stats (=file to write; .json for JSON)."),
    ("--zjit-disable",
                     "Disable ZJIT for lazily enabling it with RubyVM::ZJIT.enable."),
    ("--zjit-perf[=iseq|hir]",
                     "Dump symbols for Linux perf /tmp/perf-{}.map (default: iseq)."),
    ("--zjit-log-compiled-iseqs=path",
                     "Log compiled ISEQs to the file. The file will be truncated."),
    ("--zjit-trace-exits[=counter]",
                     "Record source on side-exit. `Counter` picks specific counter."),
    ("--zjit-trace-exits-sample-rate=num",
                     "Frequency at which to record side exits. Must be `usize`."),
    ("--zjit-trace-compiles",
                     "Record compilation phases as Perfetto trace events."),
    ("--zjit-trace-invalidation",
                     "Record invalidation events as Perfetto trace events."),
];

#[derive(Copy, Clone, Debug)]
pub enum TraceExits {
    // Trace all exits
    All,
    // Trace exits for a specific `Counter`
    Counter(Counter),
}

#[derive(Clone, Copy, Debug)]
pub enum DumpHIR {
    // Dump High-level IR without Snapshot
    WithoutSnapshot,
    // Dump High-level IR with Snapshot
    All,
    // Pretty-print bare High-level IR structs
    Debug,
}

/// --zjit-dump-lir values. Using snake_case to stringify the exact filter value.
#[allow(non_camel_case_types)]
#[derive(Clone, Copy, Debug, Hash, PartialEq, Eq)]
pub enum DumpLIR {
    /// Dump the initial LIR
    init,
    /// Dump LIR after {arch}_split
    split,
    /// Dump LIR after alloc_regs
    alloc_regs,
    /// Dump LIR after compile_exits
    compile_exits,
    /// Dump LIR after resolve_parallel_mov
    resolve_parallel_mov,
    /// Dump LIR after {arch}_scratch_split
    scratch_split,
    /// Dump live intervals grid before alloc_regs
    live_intervals,
}

#[derive(Clone, Copy, Debug)]
pub enum DumpDisasm {
    Stdout,
    File(std::os::unix::io::RawFd),
}

/// All compiler stages for --zjit-dump-lir=all.
const DUMP_LIR_ALL: &[DumpLIR] = &[
    DumpLIR::init,
    DumpLIR::split,
    DumpLIR::alloc_regs,
    DumpLIR::compile_exits,
    DumpLIR::resolve_parallel_mov,
    DumpLIR::scratch_split,
    DumpLIR::live_intervals,
];

/// Maximum value for --zjit-mem-size in MiB.
/// We set 1TiB just to avoid overflow. We could make it smaller.
const MAX_MEM_MIB: usize = 1024 * 1024;

/// Maximum value for --zjit-exec-mem-size in MiB. rb_jit_reserve_addr_space() takes the size
/// in bytes as u32, and 4095 MiB is the largest MiB value below u32::MAX (4096 MiB is 2^32 bytes).
const MAX_EXEC_MEM_MIB: usize = 4095;

/// Macro to dump LIR if --zjit-dump-lir is specified
macro_rules! asm_dump {
    ($asm:expr, $target:ident) => {
        if let Some(crate::options::Options { dump_lir: Some(dump_lirs), .. }) = unsafe { crate::options::OPTIONS.as_ref() } {
            if dump_lirs.contains(&crate::options::DumpLIR::$target) {
                println!("LIR {}:\n{}", stringify!($target), $asm);
            }
        }
    };
}
pub(crate) use asm_dump;

/// Macro to get an option value by name
macro_rules! get_option {
    // Unsafe is ok here because options are initialized
    // once before any Ruby code executes
    ($option_name:ident) => {
        unsafe { crate::options::OPTIONS.as_ref() }.unwrap().$option_name
    };
    ($option_name:ident, $default:expr) => {
        unsafe { crate::options::OPTIONS.as_ref() }.map(|opts| opts.$option_name).unwrap_or($default)
    };
}
pub(crate) use get_option;

/// Macro to reference an option value by name.
macro_rules! get_option_ref {
    ($option_name:ident) => {
        unsafe { crate::options::OPTIONS.as_ref() }.unwrap().$option_name.as_ref()
    };
}
pub(crate) use get_option_ref;

/// Set default values to ZJIT options. Setting Some to OPTIONS will make `#with_jit`
/// enable the JIT hook while not enabling compilation yet.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_prepare_options() {
    // rb_zjit_prepare_options() could be called for feature flags or $RUBY_ZJIT_ENABLE
    // after rb_zjit_parse_option() is called, so we need to handle the already-initialized case.
    if unsafe { OPTIONS.is_none() } {
        unsafe { OPTIONS = Some(Options::default()); }
    }
}

/// Parse a --zjit* command-line flag
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_parse_option(str_ptr: *const c_char) -> bool {
    parse_option(str_ptr).is_some()
}

fn parse_jit_list(path_like: &str) -> HashSet<String> {
    // Read lines from the file
    let mut result = HashSet::new();
    if let Ok(lines) = std::fs::read_to_string(path_like) {
        for line in lines.lines() {
            let trimmed = line.trim();
            if !trimmed.is_empty() {
                result.insert(trimmed.to_string());
            }
        }
    } else {
        eprintln!("Failed to read JIT list from '{path_like}'");
    }
    eprintln!("JIT list:");
    for item in &result {
        eprintln!("  {item}");
    }
    result
}

/// Expected to receive what comes after the third dash in "--zjit-*".
/// Empty string means user passed only "--zjit". C code rejects when
/// they pass exact "--zjit-".
fn parse_option(str_ptr: *const std::os::raw::c_char) -> Option<()> {
    rb_zjit_prepare_options();
    let options = unsafe { OPTIONS.as_mut().unwrap() };

    let c_str: &CStr = unsafe { CStr::from_ptr(str_ptr) };
    let opt_str: &str = c_str.to_str().ok()?;

    // Split the option name and value strings
    // Note that some options do not contain an assignment
    let parts = opt_str.split_once('=');
    let (opt_name, opt_val) = match parts {
        Some((before_eq, after_eq)) => (before_eq, after_eq),
        None => (opt_str, ""),
    };

    // Match on the option name and value strings
    match (opt_name, opt_val) {
        ("", "") => {}, // Simply --zjit

        ("mem-size", _) => match opt_val.parse::<usize>() {
            Ok(n) if (1..=MAX_MEM_MIB).contains(&n) => {
                // Convert from MiB to bytes internally for convenience
                options.mem_bytes = n * 1024 * 1024;
            }
            _ => return None,
        },

        ("exec-mem-size", _) => match opt_val.parse::<usize>() {
            Ok(n) if (1..=MAX_EXEC_MEM_MIB).contains(&n) => {
                // Convert from MiB to bytes internally for convenience
                options.exec_mem_bytes = n * 1024 * 1024;
            }
            _ => return None,
        },

        ("call-threshold", _) => match opt_val.parse() {
            Ok(n) => {
                unsafe { rb_zjit_call_threshold = n; }
                update_profile_threshold();
                update_num_exits_until_invalidate();
            },
            Err(_) => return None,
        },

        ("num-profiles", _) => match opt_val.parse() {
            Ok(n) => {
                options.num_profiles = n;
                update_profile_threshold();
            },
            Err(_) => return None,
        },

        ("num-exits-until-invalidate", _) => match opt_val.parse() {
            Ok(n) => {
                options.num_exits_until_invalidate = n;
                unsafe { NUM_EXITS_UNTIL_INVALIDATE_SET = true; }
            },
            Err(_) => return None,
        },

        ("max-versions", _) => match opt_val.parse() {
            Ok(n) => options.max_versions = n,
            Err(_) => return None,
        },

        ("inline-threshold", _) => match opt_val.parse() {
            Ok(n) => { options.inline_threshold = n; },
            Err(_) => return None,
        },

        ("inline-budget", _) => match opt_val.parse() {
            Ok(n) => { options.inline_budget = n; },
            Err(_) => return None,
        },

        ("inline-max-iterations", _) => match opt_val.parse() {
            Ok(n) => { options.inline_max_iterations = n; },
            Err(_) => return None,
        },

        ("inline-deny", csv) => {
            // Comma-separated list of qualified method names to refuse to inline,
            // matching the format produced by `qualified_method_name`. Whitespace
            // around entries is trimmed; empty entries are skipped so trailing or
            // duplicated commas don't introduce a "" sentinel into the set.
            for entry in csv.split(',') {
                let trimmed = entry.trim();
                if !trimmed.is_empty() {
                    options.inline_deny.insert(trimmed.to_string());
                }
            }
        }


        ("stats-quiet", _) => {
            options.stats = true;
            unsafe { rb_zjit_stats_p = true; }
            options.print_stats = false;
        }

        ("stats", "") => {
            options.stats = true;
            unsafe { rb_zjit_stats_p = true; }
            options.print_stats = true;
        }
        ("stats", path) => {
            // Truncate the file if it exists
            std::fs::OpenOptions::new()
                .create(true)
                .write(true)
                .truncate(true)
                .open(path)
                .map_err(|e| eprintln!("Failed to open file '{}': {}", path, e))
                .ok();
            let canonical_path = std::fs::canonicalize(opt_val).unwrap_or_else(|_| opt_val.into());
            options.stats = true;
            unsafe { rb_zjit_stats_p = true; }
            options.print_stats_file = Some(canonical_path);
        }

        ("trace-exits", exits) => {
            options.trace_side_exits = match exits {
                "" => Some(TraceExits::All),
                name => Some(Counter::get(name).map(TraceExits::Counter)?),
            }
        }

        ("trace-exits-sample-rate", sample_interval) => {
            // If not already set, then set it to `TraceExits::All` by default.
            if options.trace_side_exits.is_none() {
                options.trace_side_exits = Some(TraceExits::All);
            }
            // `sample_interval ` must provide a string that can be validly parsed to a `usize`.
            options.trace_side_exits_sample_interval = sample_interval.parse::<usize>().ok()?;
        }

        ("trace-fallbacks", "") => {
            options.trace_fallbacks = true;
        }

        ("trace-fallbacks-sample-rate", sample_interval) => {
            // If not already set, then set it.
            options.trace_fallbacks = true;
            // `sample_interval ` must provide a string that can be validly parsed to a `usize`.
            options.trace_fallbacks_sample_interval = sample_interval.parse::<usize>().ok()?;
        }

        ("trace-compiles", "") => options.trace_compiles = true,

        ("trace-invalidation", "") => options.trace_invalidation = true,

        ("debug", "") => options.debug = true,

        ("disable", "") => options.disable = true,

        ("disable-hir-opt", "") => options.disable_hir_opt = true,

        // --zjit-dump-hir dumps the actual input to the codegen, which is currently the same as --zjit-dump-hir-opt.
        ("dump-hir" | "dump-hir-opt", "") => options.dump_hir_opt = Some(DumpHIR::WithoutSnapshot),
        ("dump-hir" | "dump-hir-opt", "all") => options.dump_hir_opt = Some(DumpHIR::All),
        ("dump-hir" | "dump-hir-opt", "debug") => options.dump_hir_opt = Some(DumpHIR::Debug),
        // Any other value is a directory to dump HIR to instead of stdout. It composes with the
        // format variants, e.g. `--zjit-dump-hir=all --zjit-dump-hir=/tmp/` dumps to /tmp/hir-PID.
        ("dump-hir" | "dump-hir-opt", _) => {
            let directory = std::fs::canonicalize(&opt_val)
                .map_err(|e| eprintln!("Failed to canonicalize path '{opt_val}': {e}")).ok()?;
            if !directory.is_dir() {
                eprintln!("Path '{opt_val}' is not a directory");
                return None;
            }
            let file_name = directory.join(format!("hir-{}", std::process::id()));
            // Truncate the file if it exists
            std::fs::OpenOptions::new()
                .create(true)
                .write(true)
                .truncate(true)
                .open(&file_name)
                .map_err(|e| eprintln!("Failed to open file '{}': {e}", file_name.display()))
                .ok();
            options.dump_hir_file = Some(file_name);
            options.dump_hir_opt.get_or_insert(DumpHIR::WithoutSnapshot);
        }

        ("dump-hir-init", "") => options.dump_hir_init = Some(DumpHIR::WithoutSnapshot),
        ("dump-hir-init", "all") => options.dump_hir_init = Some(DumpHIR::All),
        ("dump-hir-init", "debug") => options.dump_hir_init = Some(DumpHIR::Debug),

        ("dump-hir-map", "") => options.dump_hir_map = true,

        ("dump-hir-graphviz", "") => options.dump_hir_graphviz = Some("/dev/stderr".into()),
        ("dump-hir-graphviz", _) => {
            // Truncate the file if it exists
            std::fs::OpenOptions::new()
                .create(true)
                .write(true)
                .truncate(true)
                .open(opt_val)
                .map_err(|e| eprintln!("Failed to open file '{opt_val}': {e}"))
                .ok();
            let opt_val = std::fs::canonicalize(opt_val).unwrap_or_else(|_| opt_val.into());
            options.dump_hir_graphviz = Some(opt_val);
        }

        ("dump-hir-iongraph", "") => options.dump_hir_iongraph = true,

        ("dump-lir", "") => options.dump_lir = Some(HashSet::from([DumpLIR::init])),
        ("dump-lir", filters) => {
            let mut dump_lirs = HashSet::new();
            for filter in filters.split(',') {
                let dump_lir = match filter {
                    "all" => {
                        for &dump_lir in DUMP_LIR_ALL {
                            dump_lirs.insert(dump_lir);
                        }
                        continue;
                    }
                    "init" => DumpLIR::init,
                    "split" => DumpLIR::split,
                    "alloc_regs" => DumpLIR::alloc_regs,
                    "compile_exits" => DumpLIR::compile_exits,
                    "resolve_parallel_mov" => DumpLIR::resolve_parallel_mov,
                    "scratch_split" => DumpLIR::scratch_split,
                    "live_intervals" => DumpLIR::live_intervals,
                    _ => {
                        let valid_options = DUMP_LIR_ALL.iter().map(|opt| format!("{opt:?}")).collect::<Vec<_>>().join(", ");
                        eprintln!("invalid --zjit-dump-lir option: '{filter}'");
                        eprintln!("valid --zjit-dump-lir options: all, {valid_options}");
                        return None;
                    }
                };
                dump_lirs.insert(dump_lir);
            }
            options.dump_lir = Some(dump_lirs);
        }

        ("dump-disasm", _) => {
            if !cfg!(feature = "disasm") {
                eprintln!("WARNING: the {opt_name} option works best when ZJIT is built in dev mode, i.e. ./configure --enable-zjit=dev");
            }

            match opt_val {
                "" => options.dump_disasm = Some(DumpDisasm::Stdout),
                directory => {
                    let path = format!("{directory}/zjit_{}.log", std::process::id());
                    match File::options().create(true).append(true).open(&path) {
                        Ok(file) => {
                            use std::os::unix::io::IntoRawFd;
                            eprintln!("ZJIT disasm dump: {path}");
                            options.dump_disasm = Some(DumpDisasm::File(file.into_raw_fd()));
                        }
                        Err(err) => eprintln!("Failed to create {path}: {err}"),
                    }
                }
            }
        }

        ("perf", "" | "iseq") => options.perf = Some(PerfMap::ISEQ),
        ("perf", "hir") => options.perf = Some(PerfMap::HIR),

        ("allowed-iseqs", _) if !opt_val.is_empty() => options.allowed_iseqs = Some(parse_jit_list(opt_val)),
        ("log-compiled-iseqs", _) if !opt_val.is_empty() => {
            // Truncate the file if it exists
            std::fs::OpenOptions::new()
                .create(true)
                .write(true)
                .truncate(true)
                .open(opt_val)
                .map_err(|e| eprintln!("Failed to open file '{opt_val}': {e}"))
                .ok();
            let opt_val = std::fs::canonicalize(opt_val).unwrap_or_else(|_| opt_val.into());
            options.log_compiled_iseqs = Some(opt_val);
        }

        ("no-exit-counting", "") => {
            options.no_exit_counting = true;
        }

        _ => return None, // Option name not recognized
    }

    // Option successfully parsed
    Some(())
}

/// Update rb_zjit_profile_threshold based on rb_zjit_call_threshold and options.num_profiles
fn update_profile_threshold() {
    if unsafe { rb_zjit_call_threshold == 1 } {
        // If --zjit-call-threshold=1, never rewrite ISEQs to profile instructions.
        unsafe { rb_zjit_profile_threshold = 0; }
    } else {
        // Otherwise, profile instructions at least once.
        let num_profiles = get_option!(num_profiles);
        unsafe { rb_zjit_profile_threshold = rb_zjit_call_threshold.saturating_sub(num_profiles.into()).max(1) };
    }
}

/// Whether --zjit-num-exits-until-invalidate was explicitly set.
static mut NUM_EXITS_UNTIL_INVALIDATE_SET: bool = false;

/// Default --zjit-num-exits-until-invalidate for a given --zjit-call-threshold.
fn default_num_exits_until_invalidate(call_threshold: CallThreshold) -> NumExits {
    // By default, recompile only after as many exits as --zjit-call-threshold (at least 5), so code
    // that runs in a burst and goes cold keeps its version instead of filling the code region.
    call_threshold.max(MIN_DEFAULT_NUM_EXITS_UNTIL_INVALIDATE)
}

/// Update options.num_exits_until_invalidate from rb_zjit_call_threshold unless set explicitly.
fn update_num_exits_until_invalidate() {
    if unsafe { !NUM_EXITS_UNTIL_INVALIDATE_SET } {
        let num_exits = default_num_exits_until_invalidate(unsafe { rb_zjit_call_threshold });
        unsafe { OPTIONS.as_mut().unwrap().num_exits_until_invalidate = num_exits; }
    }
}

/// Update --zjit-call-threshold for testing
#[cfg(test)]
pub fn set_call_threshold(call_threshold: CallThreshold) {
    unsafe { rb_zjit_call_threshold = call_threshold; }
    rb_zjit_prepare_options();
    update_profile_threshold();
    update_num_exits_until_invalidate();
}

/// Update --zjit-num-exits-until-invalidate for testing
#[cfg(test)]
pub fn set_num_exits_until_invalidate(num_exits_until_invalidate: NumExits) {
    rb_zjit_prepare_options();
    unsafe {
        OPTIONS.as_mut().unwrap().num_exits_until_invalidate = num_exits_until_invalidate;
        NUM_EXITS_UNTIL_INVALIDATE_SET = true;
    }
}

/// Update --zjit-max-versions for testing
#[cfg(test)]
pub fn set_max_versions(max_versions: usize) {
    rb_zjit_prepare_options();
    unsafe { OPTIONS.as_mut().unwrap().max_versions = max_versions; }
}

/// Update --zjit-inline-threshold for testing
#[cfg(test)]
pub fn set_inline_threshold(inline_threshold: InlineThreshold) {
    rb_zjit_prepare_options();
    unsafe { OPTIONS.as_mut().unwrap().inline_threshold = inline_threshold; }
}

/// Update --zjit-num-profiles for testing
#[cfg(test)]
pub fn set_num_profiles(num_profiles: NumProfiles) {
    rb_zjit_prepare_options();
    unsafe { OPTIONS.as_mut().unwrap().num_profiles = num_profiles; }
    update_profile_threshold();
}

/// Set --zjit-mem-size for testing. It's used to force OOM in tests.
#[cfg(test)]
pub fn set_mem_bytes(mem_bytes: usize) {
    rb_zjit_prepare_options();
    unsafe { OPTIONS.as_mut().unwrap().mem_bytes = mem_bytes; }
}

/// Set --zjit-exec-mem-size for testing. It's used to force OOM in tests.
#[cfg(test)]
pub fn set_exec_mem_bytes(exec_mem_bytes: usize) {
    rb_zjit_prepare_options();
    unsafe { OPTIONS.as_mut().unwrap().exec_mem_bytes = exec_mem_bytes; }
}

/// Enable --zjit-stats for testing
#[cfg(test)]
pub fn enable_zjit_stats() {
    rb_zjit_prepare_options();
    unsafe {
        OPTIONS.as_mut().unwrap().stats = true;
        rb_zjit_stats_p = true;
    }
}

/// Enable --zjit-disable-hir-opt for testing
#[cfg(test)]
pub fn disable_hir_opt() {
    rb_zjit_prepare_options();
    unsafe { OPTIONS.as_mut() }.unwrap().disable_hir_opt = true;
}

/// Print ZJIT options for `ruby --help`. `width` is width of option parts, and
/// `columns` is indent width of descriptions.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_show_usage(help: c_int, highlight: c_int, width: c_uint, columns: c_int) {
    for &(name, description) in ZJIT_OPTIONS.iter() {
        unsafe extern "C" {
            fn ruby_show_usage_line(name: *const c_char, secondary: *const c_char, description: *const c_char,
                                    help: c_int, highlight: c_int, width: c_uint, columns: c_int);
        }
        let name = CString::new(name).unwrap();
        let description = CString::new(description).unwrap();
        unsafe { ruby_show_usage_line(name.as_ptr(), null(), description.as_ptr(), help, highlight, width, columns) }
    }
}

/// Macro to print a message only when --zjit-debug is given
macro_rules! debug {
    ($($msg:tt)*) => {
        if $crate::options::get_option!(debug) {
            eprintln!($($msg)*);
        }
    };
}
pub(crate) use debug;

/// Return true if ZJIT should be enabled at boot.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_option_enable() -> bool {
    if unsafe { OPTIONS.as_ref() }.is_some_and(|opts| !opts.disable) {
        true
    } else {
        false
    }
}

/// Return Qtrue if --zjit-stats has been specified.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_stats_enabled_p(_ec: EcPtr, _self: VALUE) -> VALUE {
    // Builtin zjit.rb calls this even if ZJIT is disabled, so OPTIONS may not be set.
    if unsafe { OPTIONS.as_ref() }.is_some_and(|opts| opts.stats) {
        Qtrue
    } else {
        Qfalse
    }
}

/// Return Qtrue if stats should be printed at exit.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_print_stats_p(_ec: EcPtr, _self: VALUE) -> VALUE {
    // Builtin zjit.rb calls this even if ZJIT is disabled, so OPTIONS may not be set.
    if unsafe { OPTIONS.as_ref() }.is_some_and(|opts| opts.stats && opts.print_stats) {
        Qtrue
    } else {
        Qfalse
    }
}

/// Return path if stats should be printed at exit to a specified file, else Qnil.
#[unsafe(no_mangle)]
pub extern "C" fn rb_zjit_get_stats_file_path_p(_ec: EcPtr, _self: VALUE) -> VALUE {
    if let Some(opts) = unsafe { OPTIONS.as_ref() } {
        if let Some(ref path) = opts.print_stats_file {
            return rust_str_to_ruby(path.as_os_str().to_str().unwrap());
        }
    }
    Qnil
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_dump_hir_path() {
        unsafe { OPTIONS = Some(Options::default()); }

        let path = std::path::PathBuf::from("/tmp");
        let option = CString::new(format!("dump-hir={}", path.display())).unwrap();

        assert!(parse_option(option.as_ptr()).is_some());

        let options = unsafe { OPTIONS.as_ref() }.unwrap();
        // parse_option canonicalizes the path, so canonicalize the expectation too
        let expected = std::fs::canonicalize(&path).unwrap().join(format!("hir-{}", std::process::id()));
        assert_eq!(options.dump_hir_file, Some(expected.clone()));
        assert!(matches!(options.dump_hir_opt, Some(DumpHIR::WithoutSnapshot)));
        assert!(expected.exists());

        let _ = std::fs::remove_file(expected);
    }

    #[test]
    fn parse_dump_hir_path_keeps_format() {
        unsafe { OPTIONS = Some(Options::default()); }

        let path = std::path::PathBuf::from(".");
        let all = CString::new("dump-hir=all").unwrap();
        let file = CString::new(format!("dump-hir={}", path.display())).unwrap();

        assert!(parse_option(all.as_ptr()).is_some());
        assert!(parse_option(file.as_ptr()).is_some());

        let options = unsafe { OPTIONS.as_ref() }.unwrap();
        // parse_option canonicalizes the path, so canonicalize the expectation too
        let expected = std::fs::canonicalize(&path).unwrap().join(format!("hir-{}", std::process::id()));
        assert_eq!(options.dump_hir_file, Some(expected.clone()));
        assert!(matches!(options.dump_hir_opt, Some(DumpHIR::All)));
        assert!(expected.exists());

        let _ = std::fs::remove_file(expected);
    }

    #[test]
    fn parse_dump_disasm_path() {
        unsafe { OPTIONS = Some(Options::default()); }

        let dir = std::env::temp_dir();
        let expected_path = dir.join(format!("zjit_{}.log", std::process::id()));
        let option = CString::new(format!("dump-disasm={}", dir.display())).unwrap();

        assert!(parse_option(option.as_ptr()).is_some());

        let options = unsafe { OPTIONS.as_ref() }.unwrap();
        match options.dump_disasm {
            Some(DumpDisasm::File(fd)) => assert!(fd >= 0),
            _ => panic!("expected dump-disasm file output"),
        }
        assert!(expected_path.exists());

        let _ = std::fs::remove_file(expected_path);
    }

    #[test]
    fn parse_exec_mem_size_rejects_sizes_that_overflow_u32() {
        unsafe { OPTIONS = Some(Options::default()); }

        let parse = |option: &str| {
            let option = CString::new(option).unwrap();
            parse_option(option.as_ptr()).is_some()
        };

        // 4095 MiB is the largest size whose byte count fits in u32.
        assert!(parse("exec-mem-size=4095"));
        assert_eq!(get_option!(exec_mem_bytes), 4095 * 1024 * 1024);

        // 4096 MiB is 2^32 bytes, which truncates to 0 when cast to u32.
        assert!(!parse("exec-mem-size=4096"));
        assert!(!parse("exec-mem-size=4097"));

        // Rejected values must not modify the option.
        assert_eq!(get_option!(exec_mem_bytes), 4095 * 1024 * 1024);
    }

    fn reset_options() {
        unsafe {
            OPTIONS = None;
            rb_zjit_call_threshold = DEFAULT_CALL_THRESHOLD;
            rb_zjit_profile_threshold = DEFAULT_CALL_THRESHOLD - CallThreshold::from(DEFAULT_NUM_PROFILES);
            NUM_EXITS_UNTIL_INVALIDATE_SET = false;
        }
    }

    fn parse(option: &str) -> bool {
        let option = CString::new(option).unwrap();
        parse_option(option.as_ptr()).is_some()
    }

    #[test]
    fn parse_num_exits_until_invalidate_defaults_to_call_threshold() {
        reset_options();
        rb_zjit_prepare_options();
        assert_eq!(get_option!(num_exits_until_invalidate), DEFAULT_CALL_THRESHOLD);

        assert!(parse("call-threshold=100"));
        assert_eq!(get_option!(num_exits_until_invalidate), 100);

        assert!(parse("call-threshold=2"));
        assert_eq!(get_option!(num_exits_until_invalidate), MIN_DEFAULT_NUM_EXITS_UNTIL_INVALIDATE);

        assert!(parse("call-threshold=40"));
        assert_eq!(get_option!(num_exits_until_invalidate), 40);
    }

    #[test]
    fn parse_num_exits_until_invalidate_order_independent() {
        reset_options();
        assert!(parse("call-threshold=100"));
        assert!(parse("num-exits-until-invalidate=1"));
        assert_eq!(get_option!(num_exits_until_invalidate), 1);

        reset_options();
        assert!(parse("num-exits-until-invalidate=1"));
        assert!(parse("call-threshold=100"));
        assert_eq!(get_option!(num_exits_until_invalidate), 1);

        reset_options();
        assert!(!parse("num-exits-until-invalidate=invalid"));
        assert!(parse("call-threshold=100"));
        assert_eq!(get_option!(num_exits_until_invalidate), 100);
    }

    #[test]
    fn set_call_threshold_respects_explicit_num_exits_until_invalidate() {
        reset_options();
        set_call_threshold(40);
        assert_eq!(get_option!(num_exits_until_invalidate), 40);
        set_call_threshold(2);
        assert_eq!(get_option!(num_exits_until_invalidate), MIN_DEFAULT_NUM_EXITS_UNTIL_INVALIDATE);
        set_num_exits_until_invalidate(1);
        assert_eq!(get_option!(num_exits_until_invalidate), 1);

        reset_options();
        set_num_exits_until_invalidate(1);
        set_call_threshold(40);
        assert_eq!(get_option!(num_exits_until_invalidate), 1);
    }
}
