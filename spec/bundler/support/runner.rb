# frozen_string_literal: true

require_relative "path"
require_relative "test_case"

module Spec
  # Starts test-unit for bin/rspec, with the options that it does not have.
  module Runner
    # Since failures cause us to keep a bunch of long strings in memory, stop
    # once we have a large number of failures (indicative of core pieces of
    # bundler being broken) so that running the full test suite doesn't take
    # forever due to memory constraints
    MAX_FAILURES = 25

    @failed = []
    @seed = rand(0xFFFF)

    class << self
      def run(argv)
        argv = argv.map do |arg|
          path, line = arg.match(/\A(.+\.rb):(\d+)\z/)&.captures
          Filters.add_line(path, line.to_i) if line
          path || arg
        end

        Test::Unit::AutoRunner.setup_option {|_, opts| define_options(opts) }
        collector = Test::Unit::AutoRunner.collector(:load)
        Test::Unit::AutoRunner.register_collector(:load) {|runner| collect(collector, runner) }
        Test::Unit.at_exit { report }

        defaults = ["--default-test-path=#{Path.spec_dir}", "--pattern=_spec\\.rb\\z"]
        Test::Unit::AutoRunner.run(true, nil, [*defaults, *argv]) {|runner| runner.listeners << self }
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
        opts.on("--tag=TAG", "Runs only the examples with TAG.", "You can specify this option multiple times.") {|tag| Filters.add_tag(tag) }
        opts.on("--seed=SEED", Integer, "Runs the examples in the same order as a run with SEED.") {|seed| @seed = seed }
        opts.on("--list-files", "Shows the files with examples to run, and runs nothing.") { @list_files = true }
        opts.on("-r", "--require=FILE", "Ignored, only for the Makefile of ruby/ruby.") {}
      end

      def collect(collector, runner)
        # test-unit takes the random order from here.
        srand(@seed)
        suite = collector[runner] || Test::Unit::TestSuite.new

        if @list_files
          puts files(suite)
          exit
        end

        # bin/parallel_rspec also starts this for files without examples to run.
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
          path = Pathname.new(example.location.path).relative_path_from(Path.source_root)
          puts "bin/rspec #{path}:#{example.location.line} # #{example.full_description}"
        end
        puts "", "Randomized with seed #{@seed}"
      end
    end
  end
end
