# frozen_string_literal: false
require 'test/unit'
require "-test-/eval"

class IseqLoadTest < Test::Unit::TestCase
  def test_rb_iseq_load_from_binary
    binary = iseq_to_binary(RubyVM::InstructionSequence.compile('1 + 1'))
    assert_equal 2, rb_iseq_load_from_binary(binary, nil, nil).eval
  end

  def test_rb_iseq_load_from_binary_overrides
    source = '[__FILE__, __dir__]'
    assert_equal iseq_eval(source, "original", "/original-realpath/file.rb"), load_iseq_eval(source, "original", "/original-realpath/file.rb")
    assert_equal iseq_eval(source, "override", nil), load_iseq_eval(source, "override", nil)
    assert_equal iseq_eval(source, nil, nil), load_iseq_eval(source, nil, nil)
  end

  def test_rb_iseq_load_from_binary_shorter_than_header
    binary = iseq_to_binary(RubyVM::InstructionSequence.compile('1 + 1'))
    [0, 4, 47].each do |len|
      assert_raise_with_message(RuntimeError, "broken binary format", "length #{len}") do
        rb_iseq_load_from_binary(binary.byteslice(0, len), nil, nil)
      end
    end
  end

  private

  def iseq_eval(source, file, path)
    iseq = RubyVM::InstructionSequence.compile(source, file, path)
    iseq.eval
  end

  def load_iseq_eval(source, file, path)
    binary = iseq_to_binary(RubyVM::InstructionSequence.compile(source))
    iseq = rb_iseq_load_from_binary(binary, file, path)
    iseq.eval
  end

  def iseq_to_binary(iseq)
    iseq.to_binary
  rescue RuntimeError => e
    omit e.message if /compile with coverage/ =~ e.message
    raise
  end
end
