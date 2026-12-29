# frozen_string_literal: true

require "stringio"

module Spec
  # `expect` with the matchers that the specs use, written the way RSpec does.
  # Add a matcher here when a spec needs one. It does not depend on the test
  # framework, only on `NotMet` failing a test.
  module Expect
    # Not a StandardError, so that a `rescue` in the code under test keeps it.
    class NotMet < Exception; end # rubocop:disable Lint/InheritException

    # The expected value can be a matcher, or an array or a hash with matchers.
    def self.match_value?(expected, actual)
      if expected.is_a?(Hash) && actual.is_a?(Hash)
        expected.size == actual.size && expected.all? {|key, value| actual.key?(key) && match_value?(value, actual[key]) }
      elsif expected.is_a?(Array) && actual.is_a?(Enumerable)
        actual = actual.to_a
        expected.size == actual.size && expected.zip(actual).all? {|pair| match_value?(*pair) }
      else
        expected == actual || expected === actual
      end
    end

    # Text of several lines is easier to compare as it is.
    def self.show(value)
      return "\n#{value}\n" if value.is_a?(String) && value.include?("\n")

      text = value.inspect
      text.size > 1000 ? "#{text[0, 500]} ... #{text[-500, 500]}" : text
    end

    def self.check_method(actual, name)
      raise NotMet, "expected #{show(actual)} to respond to `#{name}`" unless actual.respond_to?(name)
    end

    class Target
      def initialize(actual, block)
        @actual = block || actual
        @block = !block.nil?
      end

      def to(matcher, message = nil, &block)
        prepare(matcher, block)
        matcher.matches?(@actual) || raise(NotMet, message || matcher.failure_message)
      end

      def not_to(matcher, message = nil, &block)
        prepare(matcher, block)
        matcher.does_not_match?(@actual) || raise(NotMet, message || matcher.failure_message_when_negated)
      end
      alias_method :to_not, :not_to

      private

      def prepare(matcher, block)
        raise ArgumentError, "#{matcher.inspect} is not a matcher" unless matcher.is_a?(Matcher)
        raise ArgumentError, "`#{matcher.description}` needs #{@block ? "a value" : "a block"}" unless matcher.takes_block? == @block

        matcher.block = block if block
      end
    end

    class Matcher
      def initialize(name, expected = [], &test)
        @name = name
        @expected = expected
        @test = test
      end

      def matches?(actual)
        @actual = actual
        @test.call(actual)
      end

      # Lets a matcher be a part of an expected value, which can be compared with
      # values that it can not check.
      def ===(actual)
        matches?(actual)
      rescue NotMet
        false
      end

      def does_not_match?(actual)
        !matches?(actual)
      end

      # Whether the matcher runs the block of `expect { ... }`.
      def takes_block?
        false
      end

      def failure_message
        "expected #{Expect.show(@actual)}\nto #{description}"
      end

      def failure_message_when_negated
        "expected #{Expect.show(@actual)}\nnot to #{description}"
      end

      def description
        [@name, *@expected.map {|value| Expect.show(value) }].join(" ")
      end
      alias_method :inspect, :description

      def and(other)
        Both.new(self, other)
      end

      def or(other)
        Either.new(self, other)
      end
    end

    class Equal < Matcher
      def failure_message
        "expected: #{Expect.show(@expected.first)}\n     got: #{Expect.show(@actual)}#{difference}"
      end

      private

      # The lines between the common first lines and the common last lines.
      def difference
        texts = [@expected.first, @actual]
        return unless texts.all? {|text| text.is_a?(String) && text.include?("\n") }

        expected, actual = texts.map(&:lines)
        2.times do
          same = expected.zip(actual).take_while {|pair| pair.uniq.one? }.size
          expected, actual = [expected, actual].map {|lines| lines.drop(same).reverse }
        end
        "\ndifference (-expected +got):\n" + [*expected.map {|line| "-#{line.inspect}" }, *actual.map {|line| "+#{line.inspect}" }].join("\n")
      end
    end

    class Include < Matcher
      def initialize(expected)
        raise ArgumentError, "`include` needs an argument" if expected.empty?
        super("include", expected)
      end

      def once
        raise ArgumentError, "`once` takes a single value" unless @expected.one?
        Matcher.new("include once", @expected) {|text| text.scan(@expected.first).one? }
      end

      def matches?(actual)
        @wrong = items(actual).reject {|item| include_item?(item) }
        @wrong.empty?
      end

      def does_not_match?(actual)
        @wrong = items(actual).select {|item| include_item?(item) }
        @wrong.empty?
      end

      def description
        [@name, (@wrong || @expected).map {|item| Expect.show(item) }.join(", ")].join(" ")
      end

      private

      # Each pair of a hash is looked up on its own.
      def items(actual)
        @actual = actual
        @wrong = nil
        Expect.check_method(actual, :include?)
        return @expected unless actual.is_a?(Hash)

        @expected.flat_map {|item| item.is_a?(Hash) ? item.map {|key, value| { key => value } } : [item] }
      end

      def include_item?(item)
        if @actual.is_a?(Hash) && item.is_a?(Hash)
          item.all? {|key, value| @actual.key?(key) && Expect.match_value?(value, @actual[key]) }
        elsif @actual.is_a?(String) && item.is_a?(Regexp)
          @actual.match?(item)
        else
          values = @actual.is_a?(Hash) ? @actual.keys : @actual
          values.include?(item) || (values.respond_to?(:any?) && values.any? {|value| Expect.match_value?(item, value) })
        end
      end
    end

    class RaiseError < Matcher
      attr_writer :block

      def initialize(expected, block)
        super("raise error", expected)
        @class = expected.first.is_a?(Module) ? expected.first : Exception
        @message = expected.find {|value| !value.is_a?(Module) }
        @block = block
      end

      def takes_block?
        true
      end

      def matches?(action)
        @error = error_of(action)
        return false unless @class === @error && (@message.nil? || Expect.match_value?(@message, @error.message))

        @block&.call(@error)
        true
      end

      # Any other error would go unnoticed.
      def does_not_match?(action)
        raise ArgumentError, "`not_to raise_error` takes no error" if @expected.any?
        super
      end

      def failure_message
        "expected the block to #{description}, but #{@error ? "it raised #{@error.full_message(highlight: false)}" : "nothing was raised"}"
      end

      def failure_message_when_negated
        "expected the block to raise nothing, but it raised #{@error.full_message(highlight: false)}"
      end

      private

      def error_of(action)
        action.call
        nil
      rescue Exception => e # rubocop:disable Lint/RescueException
        e
      end
    end

    class Output < Matcher
      def initialize(expected)
        super("output", [expected])
      end

      def to_stdout
        @stream = :stdout
        self
      end

      def to_stderr
        @stream = :stderr
        self
      end

      def takes_block?
        true
      end

      def matches?(action)
        @actual = capture(&action)
        Expect.match_value?(@expected.first, @actual)
      end

      def description
        "#{super} to #{@stream}"
      end

      private

      def capture
        captured = StringIO.new
        case @stream
        when :stdout
          original = $stdout
          $stdout = captured
        when :stderr
          original = $stderr
          $stderr = captured
        else
          raise ArgumentError, "`output` needs `to_stdout` or `to_stderr`"
        end
        yield
        captured.string
      ensure
        $stdout = original if original && @stream == :stdout
        $stderr = original if original && @stream == :stderr
      end
    end

    class Change < Matcher
      def initialize(value)
        super("change the value")
        @value = value
      end

      def takes_block?
        true
      end

      def matches?(action)
        @before = @value.call
        # The hash changes if the block changes the object itself.
        hash = @before.hash
        action.call
        @actual = @value.call
        @before != @actual || hash != @actual.hash
      end

      def failure_message
        "expected the block to change #{Expect.show(@before)}"
      end

      def failure_message_when_negated
        "expected the block not to change #{Expect.show(@before)}\nbut it is now #{Expect.show(@actual)}"
      end
    end

    # What a matcher does with `not_to`, for the places that take a matcher.
    class Negated < Matcher
      def initialize(matcher)
        super("not")
        @matcher = matcher
      end

      def matches?(actual)
        @matcher.does_not_match?(actual)
      end

      def does_not_match?(actual)
        @matcher.matches?(actual)
      end

      def failure_message
        @matcher.failure_message_when_negated
      end

      def failure_message_when_negated
        @matcher.failure_message
      end

      def description
        "not #{@matcher.description}"
      end
    end

    class Compound < Matcher
      def initialize(name, left, right)
        super(name)
        @matchers = [left, right]
      end

      def does_not_match?(_actual)
        raise ArgumentError, "`not_to` does not take `#{description}`"
      end

      def failure_message
        @failed.map(&:failure_message).join("\n")
      end

      def description
        @matchers.map(&:description).join(" #{@name} ")
      end
    end

    class Both < Compound
      def initialize(left, right)
        raise ArgumentError, "`and` takes two matchers for a value or two for a block" unless left.takes_block? == right.takes_block?
        # The inner matcher has to take the error, or it does not see the end.
        left, right = right, left if left.is_a?(RaiseError)
        super("and", left, right)
      end

      def takes_block?
        @matchers.first.takes_block?
      end

      def matches?(actual)
        left, right = @matchers
        # One matcher runs inside the other, so that the block runs once.
        inner = nil
        outer = left.matches?(takes_block? ? proc { inner = right.matches?(actual) } : actual)
        inner = right.matches?(actual) unless takes_block?

        @failed = [(left unless outer), (right unless inner)].compact
        @failed.empty?
      end
    end

    class Either < Compound
      def initialize(left, right)
        super("or", left, right)
      end

      def matches?(actual)
        @failed = @matchers.reject {|matcher| matcher.matches?(actual) }
        @failed.size < 2
      end
    end

    # `be > 1` and so on.
    class Comparison
      [:==, :>, :>=, :<, :<=].each do |operator|
        define_method(operator) do |expected|
          Matcher.new("be #{operator}", [expected]) {|actual| actual.public_send(operator, expected) }
        end
      end
    end

    def expect(*actual, &block)
      raise ArgumentError, "`expect` takes either a value or a block" unless actual.size == (block ? 0 : 1)
      Target.new(actual.first, block)
    end

    # The first failure ends the example, so there is nothing to collect.
    def aggregate_failures
      yield
    end

    def eq(expected)
      Equal.new("eq", [expected]) {|actual| actual == expected }
    end

    def eql(expected)
      Matcher.new("eql", [expected]) {|actual| actual.eql?(expected) }
    end

    def equal(expected)
      Matcher.new("equal", [expected]) {|actual| actual.equal?(expected) }
    end

    def be(*expected)
      expected.empty? ? Comparison.new : equal(*expected)
    end

    def be_truthy
      Matcher.new("be truthy") {|actual| actual }
    end

    def be_falsey
      Matcher.new("be falsey", &:!)
    end
    alias_method :be_falsy, :be_falsey

    def be_a(expected)
      Matcher.new("be a kind of", [expected]) {|actual| expected === actual }
    end
    alias_method :a_kind_of, :be_a

    def respond_to(name)
      Matcher.new("respond to", [name]) {|actual| actual.respond_to?(name) }
    end

    def have_attributes(expected)
      Matcher.new("have attributes", [expected]) do |actual|
        expected.all? {|name, value| Expect.match_value?(value, actual.public_send(name)) }
      end
    end

    def match(expected)
      Matcher.new("match", [expected]) do |actual|
        Expect.match_value?(expected, actual) || ([String, Regexp].include?(expected.class) && actual&.match?(expected))
      end
    end

    def start_with(*expected)
      Matcher.new("start with", expected) do |actual|
        next expected.all? {|text| actual.start_with?(text) } if actual.is_a?(String)

        Expect.check_method(actual, :first)
        Expect.match_value?(expected, actual.first(expected.size))
      end
    end
    alias_method :a_string_starting_with, :start_with

    def end_with(*expected)
      Matcher.new("end with", expected) do |actual|
        next expected.all? {|text| actual.end_with?(text) } if actual.is_a?(String)

        Expect.check_method(actual, :last)
        Expect.match_value?(expected, actual.last(expected.size))
      end
    end
    alias_method :a_string_ending_with, :end_with

    # The same values in any order.
    def match_array(expected)
      raise ArgumentError, "`match_array` and `contain_exactly` take no matchers" if expected.any?(Matcher)

      Matcher.new("contain exactly", [expected]) do |actual|
        expected.size == actual.size && expected.all? {|value| expected.count(value) == actual.count(value) }
      end
    end

    def contain_exactly(*expected)
      match_array(expected)
    end

    def all(matcher)
      Matcher.new("all #{matcher.description}") {|actual| actual.all? {|value| matcher.matches?(value) } }
    end

    def include(*expected)
      Include.new(expected)
    end

    def exclude(*expected)
      Negated.new(include(*expected))
    end

    def raise_error(*expected, &block)
      RaiseError.new(expected, block)
    end

    def output(expected)
      Output.new(expected)
    end

    def change(&value)
      Change.new(value)
    end

    def exist
      predicate_matcher("exist", :exist?)
    end

    # `be_empty` calls `empty?`, `be_a_directory` calls `directory?` and
    # `have_key` calls `has_key?`.
    def method_missing(name, *args, &block)
      predicate = name.to_s.sub(/\Abe_(?:an?_)?(?=.)/, "").sub(/\Ahave_/, "has_")
      return super if predicate == name.to_s

      predicate_matcher(name.to_s.tr("_", " "), :"#{predicate}?", args, &block)
    end

    def respond_to_missing?(name, include_private = false)
      name.start_with?("be_", "have_") || super
    end

    private

    def predicate_matcher(description, predicate, args = [], &block)
      Matcher.new(description, args) do |actual|
        Expect.check_method(actual, predicate)
        actual.public_send(predicate, *args, &block)
      end
    end
  end
end
