# frozen_string_literal: true

require "test/unit/assertions"
require_relative "expect"

module Spec
  # Reads the body of a spec file, which is written the way RSpec does, and runs
  # the examples in it. Bundler::TestCase makes a test of each example.
  #
  # An example runs on an instance of its group and not on the test case, where
  # helpers such as `run` and `let(:name)` would replace methods of test-unit.
  #
  # Only what the specs use is here. Prefer the methods of test-unit when a spec
  # needs something else. `assert_equal` and the others work in an example.
  class ExampleGroup
    include Test::Unit::Assertions
    include Expect

    # Raised in place of SystemExit, so that the other examples still run.
    class Exited < StandardError; end

    Location = Struct.new(:path, :line) do
      def self.of(caller_location)
        new(File.realpath(caller_location.absolute_path || caller_location.path), caller_location.lineno)
      end
    end

    # The lines where the groups and examples of each file start.
    STARTS = Hash.new {|lines, path| lines[path] = [] }

    class Example
      attr_reader :group, :description, :metadata, :block, :location

      def initialize(group, description, metadata, location, block)
        @group = group
        @description = description
        @metadata = metadata
        @location = location
        @block = block
        @exception = nil
      end

      # Where the example and the groups around it start.
      def locations
        [*group.chain.filter_map(&:location), location]
      end

      # The spec file, also for an example of shared examples in another file.
      def file
        locations.first.path
      end

      def full_description
        ExampleGroup.join_words([*group.chain.flat_map(&:words), description])
      end

      # The failure of the example, also for the hooks. A skipped one has none.
      def exception
        @exception unless @exception.is_a?(Test::Unit::OmittedError)
      end

      def run(test)
        @exception = nil
        outer_example = ExampleGroup.current_example
        ExampleGroup.current_example = self
        group.new(test).run_example(self)
        return unless @exception

        clean_backtrace
        raise @exception
      ensure
        ExampleGroup.current_example = outer_example
      end

      # Keeps the first failure, so that the remaining hooks run.
      def capture
        yield
      rescue NoMemoryError, SignalException
        raise
      rescue SystemExit => e
        @exception = Exited.new("The example called `exit(#{e.status})`").tap {|error| error.set_backtrace(e.backtrace) } unless exception
      rescue Exception => e # rubocop:disable Lint/RescueException
        @exception = e unless exception
      end

      private

      # Leaves out the code that runs the example and the matchers.
      def clean_backtrace
        backtrace = @exception.backtrace
        return unless backtrace

        backtrace = backtrace.take_while {|entry| !entry.start_with?(__FILE__) || !entry.include?("run_example") }
        backtrace.reject! {|entry| entry.start_with?("#{__FILE__}:", "#{__dir__}/expect.rb:") }
        @exception.set_backtrace(backtrace) if backtrace.any?
      end
    end

    # What an `around` hook gets.
    class Around
      def initialize(example, inner)
        @example = example
        @inner = inner
      end

      def run
        @inner.call
      end

      # For a hook that gives the example to a helper as the block to call.
      def to_proc
        @inner
      end

      def exception
        @example.exception
      end

      def metadata
        @example.metadata
      end
    end

    class << self
      attr_accessor :current_example
      attr_reader :location

      # A group for the whole file, which collects the examples of the groups in it.
      def create(args, metadata, location, &block)
        define_group(args, metadata, location, [], &block)
      end

      def describe(*args, **metadata, &block)
        define_group(args, metadata, Location.of(caller_locations(1, 1).first), &block)
      end
      alias_method :context, :describe

      def it(description = nil, *tags, **metadata, &block)
        define_example(description, tags, metadata, Location.of(caller_locations(1, 1).first), block)
      end
      alias_method :specify, :it

      # An example that is not written yet.
      def pending(description, *tags, **metadata, &_)
        define_example(description, tags, metadata, Location.of(caller_locations(1, 1).first), nil)
      end

      def let(name, &block)
        # The group itself gets another method, so that `super` calls the block
        # of the outer group.
        @lets ||= Module.new.tap {|mod| include mod }
        @lets.define_method(name, &block)
        define_method(name) { @__memoized.fetch(name) { @__memoized[name] = super() } }
      end

      def let!(name, &block)
        let(name, &block)
        before { __send__(name) }
      end

      def subject(name = :subject, &block)
        let(name, &block)
        alias_method :subject, name unless name == :subject
      end

      def subject!(name = :subject, &block)
        subject(name, &block)
        before { __send__(name) }
      end

      [:before, :after, :around].each do |kind|
        define_method(kind) do |scope = :each, &block|
          raise ArgumentError, "`#{kind}(#{scope.inspect})` is not supported" unless scope == :each
          hooks[kind] << block
        end
      end

      def shared_examples(name, &block)
        shared_blocks[name] = block
      end
      alias_method :shared_examples_for, :shared_examples

      def include_examples(name, *args, &block)
        shared = chain.reverse.filter_map {|group| group.shared_blocks[name] }.first
        raise ArgumentError, "There are no shared examples named #{name.inspect}" unless shared

        class_exec(*args, &shared)
        class_exec(&block) if block
      end

      def it_behaves_like(name, *args, &block)
        define_group(["behaves like #{name}"], {}, Location.of(caller_locations(1, 1).first)) do
          include_examples(name, *args, &block)
        end
      end
      alias_method :it_should_behave_like, :it_behaves_like

      # The groups from the outermost one, which has the hooks of all specs.
      def chain
        self == ExampleGroup ? [self] : [*superclass.chain, self]
      end

      def words
        @words ||= []
      end

      def description
        join_words(words)
      end

      # `Bundler::Dsl` and "#gem" become "Bundler::Dsl#gem".
      def join_words(words)
        words.each_cons(2).inject(words.first.to_s) do |text, (parent, child)|
          method = parent.is_a?(Module) && child.to_s.start_with?("#", ".")
          method ? "#{text}#{child}" : "#{text} #{child}"
        end
      end

      def described_class
        @described_class || (superclass.described_class unless self == ExampleGroup)
      end

      def metadata
        @metadata ||= {}
      end

      def examples
        @examples || superclass.examples
      end

      def hooks
        @hooks ||= { before: [], after: [], around: [] }
      end

      def shared_blocks
        @shared_blocks ||= {}
      end

      protected

      def setup_group(args, metadata, location, examples)
        tags, words = args.drop(1).partition {|arg| arg.is_a?(Symbol) }
        @words = [args.first, *words]
        @described_class = args.first if args.first.is_a?(Module)
        @metadata = merge_metadata(superclass.metadata, tags, metadata)
        @location = location
        @examples = examples
      end

      private

      def define_group(args, metadata, location, examples = nil, &block)
        STARTS[location.path] << location.line
        group = Class.new(self)
        group.setup_group(args, metadata, location, examples)
        group.class_exec(&block)
        group
      end

      def define_example(description, tags, metadata, location, block)
        STARTS[location.path] << location.line
        description ||= "example at line #{location.line}"
        examples << Example.new(self, description, merge_metadata(self.metadata, tags, metadata), location, block)
      end

      def merge_metadata(inherited, tags, metadata)
        inherited.merge(tags.to_h {|tag| [tag, true] }, metadata)
      end
    end

    def initialize(test = nil)
      @__test = test
      @__memoized = {}
    end

    def run_example(example)
      groups = self.class.chain
      before, around = [:before, :around].map {|kind| groups.flat_map {|group| group.hooks[kind] } }
      after = groups.reverse.flat_map {|group| group.hooks[:after].reverse }

      body = lambda do
        example.capture do
          before.each {|hook| instance_exec(example, &hook) }
          instance_exec(example, &example.block)
        end
        after.each {|hook| example.capture { instance_exec(example, &hook) } }
      end

      around.reverse.inject(body) do |inner, hook|
        -> { example.capture { instance_exec(Around.new(example, inner), &hook) } }
      end.call
    end

    def described_class
      self.class.described_class
    end

    # Used if a group does not define a subject.
    def subject
      @__memoized.fetch(:subject) { @__memoized[:subject] = described_class.is_a?(Class) ? described_class.new : described_class }
    end

    def skip(reason = "No reason given")
      raise Test::Unit::OmittedError, reason
    end

    def expect(...)
      add_assertion
      super
    end

    private

    # test-unit counts the assertions of a test.
    def add_assertion
      @__test&.count_assertion
    end
  end
end
