# frozen_string_literal: true

require_relative "path"

module Spec
  # Starts test-unit for the Bundler specs, with the options that it does not have.
  # One spec file runs in this process, and more than one in a process each.
  module Runner
    # Since failures cause us to keep a bunch of long strings in memory, stop
    # once we have a large number of failures (indicative of core pieces of
    # bundler being broken) so that running the full test suite doesn't take
    # forever due to memory constraints
    MAX_FAILURES = 25

    @failed = []
    @seed = rand(0xFFFF)
    @tags = []

    class << self
      # The arguments that are not options or their values.
      def paths(argv)
        paths = []
        parser = Test::Unit::AutoRunner.new(true).options
        define_options(parser)
        parser.order(argv) {|path| paths << path }
        paths
      rescue OptionParser::ParseError => e
        abort e.message
      end

      # The value of an option can be equal to a path, so this compares the objects.
      def without(argv, paths)
        argv.reject {|arg| paths.any? {|path| path.equal?(arg) } }
      end

      def run(argv)
        require_relative "filters"

        paths = paths(argv)
        options = without(argv, paths)
        paths = [Path.spec_dir.to_s] if paths.empty?
        @tags.each {|tag| Filters.add_tag(tag) }

        if parallel?(paths)
          require_relative "parallel_runner"
          ParallelRunner.run_files(paths, options)
        else
          run_in_process(paths, options)
        end
      end

      def attach_to_mediator(mediator)
        mediator.add_listener(Test::Unit::TestCase::FINISHED_OBJECT) do |test|
          @failed << test.example if test.is_a?(Bundler::TestCase) && test.failed?
        end
        mediator.add_listener(Test::Unit::TestResult::FINISHED) do |result|
          result.stop if ENV["CI"] && @failed.size >= MAX_FAILURES
        end
      end

      private

      def define_options(opts)
        opts.separator ""
        opts.separator "Only for the Bundler specs:"
        opts.on("--tag=TAG", "Runs only the examples with TAG.", "You can specify this option multiple times.") {|tag| @tags |= [tag] }
        opts.on("--seed=SEED", Integer, "Runs the examples in the same order as a run with SEED.") {|seed| @seed = seed }
        opts.on("--[no-]parallel[=MODE]", "Runs a process for each spec file, whatever MODE is.", "(the default for more than one file)") {|parallel| @parallel = parallel != false }
        opts.on("--list-files", "Shows the files with examples to run, and runs nothing.") { @list_files = true }
      end

      def parallel?(paths)
        # ParallelRunner sets TEST_ENV_NUMBER for the processes that it starts.
        return false if @list_files || ENV["TEST_ENV_NUMBER"]
        return @parallel unless @parallel.nil?

        paths.any? {|path| File.directory?(path) } || paths.map {|path| path.sub(/:\d+\z/, "") }.uniq.size > 1
      end

      def run_in_process(paths, options)
        $VERBOSE = true
        $LOAD_PATH.unshift(Path.spec_dir.to_s)
        require_relative "../spec_helper"

        files = paths.map do |arg|
          path, line = arg.match(/\A(.+\.rb):(\d+)\z/)&.captures
          Filters.add_line(path, line.to_i) if line
          path || arg
        end

        Test::Unit::AutoRunner.setup_option {|_, opts| define_options(opts) }
        collector = Test::Unit::AutoRunner.collector(:load)
        Test::Unit::AutoRunner.register_collector(:load) {|runner| collect(collector, runner) }
        Test::Unit.at_exit { report }

        Test::Unit::AutoRunner.run(true, nil, ["--pattern=_spec\\.rb\\z", *files, *options]) {|runner| runner.listeners << self }
      end

      def collect(collector, runner)
        # test-unit takes the random order from here.
        srand(@seed)
        suite = collector[runner] || Test::Unit::TestSuite.new

        if @list_files
          puts files(suite)
          exit
        end

        # ParallelRunner also starts this for files without examples to run.
        return suite unless suite.empty? && !ENV["TEST_ENV_NUMBER"]

        warn "No examples matched, so nothing was run."
        nil
      end

      def files(suite)
        suite.tests.flat_map do |test|
          next files(test) if test.is_a?(Test::Unit::TestSuite)
          abort "A spec file failed to load." unless test.is_a?(Bundler::TestCase)
          test.example.file
        end.uniq
      end

      def report
        puts "", "Failed examples:", "" if @failed.any?
        @failed.each do |example|
          location = example.location
          puts "#{Path.rerun_command(location.path)}:#{location.line} # #{example.full_description}"
        end
        puts "", "Randomized with seed #{@seed}"
      end
    end
  end
end
