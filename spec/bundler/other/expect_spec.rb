# frozen_string_literal: true

Bundler::TestCase.describe Spec::Expect do
  # These raise on their own, because an `expect` that never fails could not
  # report itself.
  def assert_equal(expected, actual)
    raise "expected #{expected.inspect}, got #{actual.inspect}" unless expected == actual
  end

  def failure
    yield
    nil
  rescue described_class::NotMet => e
    e.message
  end

  # Takes a value or a block that the matcher accepts and one that it rejects.
  def check(accepted, rejected)
    accepted, rejected = [accepted, rejected].map {|actual| actual.is_a?(Proc) ? expect(&actual) : expect(actual) }

    assert_equal nil, failure { accepted.to yield }
    assert_equal nil, failure { rejected.not_to yield }
    assert_equal String, failure { accepted.not_to yield }.class
    assert_equal String, failure { rejected.to yield }.class
  end

  it "compares values" do
    check(1.0, 2) { eq 1 }
    check(1, 1.0) { eql 1 }
    check(:a, "a") { equal :a }
    check(true, 1) { be true }
    check(2, 1) { be > 1 }
    check(1, 2) { be <= 1 }
    check(1, nil) { be_truthy }
    check(nil, 1) { be_falsey }
    check("a", :a) { be_a String }
    check("a", 1) { respond_to :upcase }
    check([1], []) { have_attributes size: 1 }
    check([2, 1, 1], [1, 2, 2]) { contain_exactly 1, 1, 2 }
    check(%w[a.rb b.rb], %w[a.rb b.c]) { all(end_with(".rb")) }
    check("abc", "bcd") { start_with "a" }
    check([1, 2, 3], [2, 1]) { start_with 1, 2 }
    check("abc", "ab") { end_with "c" }
    check([1, 2, 3], [3, 2]) { end_with 2, 3 }

    assert_equal "expected nil to respond to `last`", failure { expect(nil).not_to end_with("a") }
  end

  it "matches patterns and nested values" do
    check("foo.rb", "foo_rb") { match(/\.rb/) }
    check("foo.rb", "bar") { match "f.o" }
    check("foo.rb", nil) { match "foo" }
    check([1, ["a", { b: 2 }]], [1, ["a", { b: "2" }]]) { match [1, [a_kind_of(String), { b: 2 }]] }
    check([1, 2], [1, 2, 3]) { match [1, 2] }
    check({ a: 1 }, { a: 1, b: 2 }) { match(a: 1) }
    check([nil, 1, "ab"], [nil, 1, "ba"]) { include a_string_starting_with("a") }
    check([nil, "ab"], [nil, "b"]) { include include("a") }
  end

  it "looks for each of the included values" do
    check("abc", "xyz") { include "a", /c$/ }
    check(%w[abc d], %w[xyz]) { include a_string_starting_with("a"), "d" }
    check({ a: 1, "b" => 2 }, { a: 2 }) { include "b", a: 1 }
    check("ab", "abab") { include("ab").once }
    check("ab", "abc") { exclude "c" }

    # Neither all nor none of the values are included.
    assert_equal "expected \"ab\"\nto include \"c\"", failure { expect("ab").to include("a", "c") }
    assert_equal "expected \"ab\"\nnot to include \"a\"", failure { expect("ab").not_to include("a", "c") }
    assert_equal String, failure { expect({ a: 1 }).not_to include(a: 1, b: 2) }.class
    assert_equal "expected nil to respond to `include?`", failure { expect(nil).not_to include("a") }
  end

  it "calls predicates" do
    check([], [1]) { be_empty }
    check(nil, false) { be_nil }
    check(Pathname.new(__dir__), Pathname.new(__FILE__)) { be_a_directory }
    check(Pathname.new(__FILE__), Pathname.new("#{__FILE__}.missing")) { exist }
    check({ a: 1 }, { b: 1 }) { have_key :a }
    check([1, 2], [1]) { be_any {|value| value > 1 } }

    assert_equal "expected nil to respond to `empty?`", failure { expect(nil).not_to be_empty }
    assert_equal "expected \"a\" to respond to `exist?`", failure { expect("a").not_to exist }
  end

  it "checks what a block does" do
    value = 0
    check(-> { value += 1 }, -> { value }) { change { value } }
    list = []
    check(-> { list << 1 }, -> { list }) { change { list } }
    check(-> { puts "a" }, -> { puts "b" }) { output("a\n").to_stdout }
    check(-> { warn "a" }, -> { warn "b" }) { output(/a/).to_stderr }
    check(-> { raise "a" }, -> {}) { raise_error }
  end

  it "checks the class and the message of an error" do
    action = -> { raise ArgumentError, "wrong" }

    [[], [ArgumentError], [StandardError, /wro/], [ArgumentError, "wrong"], ["wrong"]].each do |expected|
      assert_equal nil, failure { expect(&action).to raise_error(*expected) }
    end
    [[KeyError], [ArgumentError, "wro"], [ArgumentError, /right/], ["right"]].each do |expected|
      assert_equal true, failure { expect(&action).to raise_error(*expected) }.include?("wrong (ArgumentError)")
    end
    assert_equal "expected the block to raise error KeyError, but nothing was raised", failure { expect {}.to raise_error(KeyError) }

    assert_equal "expected: 1\n     got: \"wrong\"", failure { expect(&action).to raise_error(ArgumentError) {|e| expect(e.message).to eq(1) } }
    assert_equal "expected: 2\n     got: \"wrong\"", failure { expect(&action).to(raise_error(ArgumentError)) {|e| expect(e.message).to eq(2) } }
  end

  it "combines matchers" do
    assert_equal nil, failure { expect("ab").to include("a").and include("b") }
    assert_equal "expected \"ab\"\nto include \"c\"\nexpected \"ab\"\nto include \"d\"", failure { expect("ab").to include("c").and include("d") }
    assert_equal nil, failure { expect("ab").to include("c").or include("b") }
    assert_equal String, failure { expect("ab").to include("c").or include("d") }.class

    runs = 0
    action = lambda do
      puts(runs += 1)
      warn "err"
    end
    assert_equal nil, failure { expect(&action).to output("1\n").to_stdout.and output("err\n").to_stderr }
    assert_equal String, failure { expect(&action).to output("1\n").to_stdout.and output("err\n").to_stderr }.class
    assert_equal 2, runs

    action = lambda do
      puts "a"
      raise "b"
    end
    [raise_error("b").and(output("a\n").to_stdout), output("a\n").to_stdout.and(raise_error("b"))].each do |matcher|
      assert_equal nil, failure { expect(&action).to matcher }
    end
  end

  it "shows the lines that differ" do
    message = failure { expect("a\nb\nc\nd\n").to eq("a\nB\nc\nd\n") }
    assert_equal ["difference (-expected +got):", '-"B\n"', '+"b\n"'], message.lines(chomp: true).last(3)
  end

  it "rejects what it can not check" do
    [
      -> { expect },
      -> { expect(1).to 1 },
      -> { expect(1).to be },
      -> { expect(1).to raise_error },
      -> { expect {}.not_to eq(1) },
      -> { expect {}.not_to raise_error(KeyError) },
      -> { expect {}.to output("") },
      -> { expect(1).to include },
      -> { expect(["a"]).not_to contain_exactly(a_string_starting_with("a")) },
      -> { expect(1).not_to eq(1).and(eq(2)) },
      -> { expect {}.to raise_error.and(eq(1)) },
    ].each do |action|
      error = begin
        action.call
      rescue ArgumentError => e
        e
      end
      assert_equal ArgumentError, error.class
    end
  end
end
