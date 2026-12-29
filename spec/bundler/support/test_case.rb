# frozen_string_literal: true

require "test/unit"
require_relative "example_group"
require_relative "filters"
require_relative "shards"

module Bundler
  # The specs run on test-unit. A spec file starts with `Bundler::TestCase.describe`,
  # which defines a test case with a test for each example.
  class TestCase < Test::Unit::TestCase
    # test-unit shows the lines around a failure only if it knows where the test is.
    class Error < Test::Unit::Error
      attr_reader :source_location

      def initialize(name, exception, source_location:, **options)
        super(name, exception, options)
        @source_location = source_location
      end

      # The output of a command can have any bytes.
      def message
        super.scrub
      end
    end

    self.test_order = :random

    class << self
      def describe(*args, **metadata, &block)
        location = Spec::ExampleGroup::Location.of(caller_locations(1, 1).first)
        shard = Spec::Shards.tags(location.path)
        if shard.empty? && !metadata[:realworld] && !Spec::Path.ruby_core?
          warn "#{location.path} is not assigned to any shard. see spec/support/shards.rb for details."
        end

        group = Spec::ExampleGroup.create(args, metadata.merge(shard), location, &block)

        test_case = Class.new(self)
        test_case.define_singleton_method(:name) { group.description }
        group.examples.each {|example| test_case.add_example(example, group) }
        test_case
      end

      def examples
        @examples ||= {}
      end

      protected

      def add_example(example, group)
        description = example.full_description.delete_prefix(group.description).lstrip
        name = "test: #{description}"
        # The same shared examples can be used twice in a group.
        name = "test: #{description} (#{examples.size + 1})" if examples.key?(name)

        examples[name] = example
        location = example.location
        attribute(:source_location, [location.path, location.line], {}, name)
        define_method(name) { run_example(example) }
      end
    end

    def example
      self.class.examples[method_name]
    end

    def valid?
      super && Spec::Filters.run?(example)
    end

    def failed?
      @failed
    end

    def count_assertion
      add_assertion
    end

    private

    def run_example(example)
      return pend("Not yet implemented") unless example.block

      example.run(self)
    rescue Spec::Expect::NotMet => e
      failure = Test::Unit::AssertionFailedError.new(e.message)
      failure.set_backtrace(e.backtrace)
      raise failure, cause: nil
    end

    def add_failure(message, backtrace, options = {})
      @failed = true
      super(message.scrub, backtrace, options)
    end

    def add_error(exception)
      @failed = true
      current_result.add_error(Error.new(name, exception, method_name: method_name, source_location: self[:source_location]))
    end
  end
end
