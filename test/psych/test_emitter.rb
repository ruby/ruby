# -*- coding: utf-8 -*-
# frozen_string_literal: true

require_relative 'helper'

module Psych
  class TestEmitter < TestCase
    # Calls the block with the emitter it is writing for, once, from #write.
    class ReentrantOutput
      attr_accessor :emitter
      attr_reader :inner_error, :string

      def initialize &reenter
        @emitter     = nil
        @reenter     = reenter
        @inner_error = nil
        @string      = ''.dup
      end

      def write data
        reenter, @reenter = @reenter, nil

        begin
          reenter.call @emitter if reenter
        rescue => e
          @inner_error = e
        end

        @string << data
        data.bytesize
      end
    end

    def setup
      super
      @out = StringIO.new(''.dup)
      @emitter = Psych::Emitter.new @out
    end

    def test_line_width
      @emitter.line_width = 10
      assert_equal 10, @emitter.line_width
    end

    def test_set_canonical
      if libfyaml?
        # The libfyaml backend has no canonical mode and rejects enabling it.
        assert_raise(NotImplementedError) { @emitter.canonical = true }
        @emitter.canonical = false
        assert_equal false, @emitter.canonical
        return
      end

      @emitter.canonical = true
      assert_equal true, @emitter.canonical

      @emitter.canonical = false
      assert_equal false, @emitter.canonical
    end

    def test_indentation_set
      assert_equal 2, @emitter.indentation
      @emitter.indentation = 5
      assert_equal 5, @emitter.indentation
    end

    def test_emit_utf_8
      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], [], false
      @emitter.scalar '日本語', nil, nil, false, true, 1
      @emitter.end_document true
      @emitter.end_stream
      assert_match('日本語', @out.string)
    end

    def test_start_stream_arg_error
      assert_raise(TypeError) do
        @emitter.start_stream 'asdfasdf'
      end
    end

    def test_start_doc_arg_error
      @emitter.start_stream Psych::Nodes::Stream::UTF8

      [
        [nil, [], false],
        [[nil, nil], [], false],
        [[], 'foo', false],
        [[], ['foo'], false],
        [[], [nil,nil], false],
        [[1,1], [[nil, "tag:TALOS"]], 0],
      ].each do |args|
        assert_raise(TypeError) do
          @emitter.start_document(*args)
        end
      end
    end

    def test_scalar_arg_error
      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], [], false

      [
        [:foo, nil, nil, false, true, 1],
        ['foo', Object.new, nil, false, true, 1],
        ['foo', nil, Object.new, false, true, 1],
        ['foo', nil, nil, false, true, :foo],
        [nil, nil, nil, false, true, 1],
      ].each do |args|
        assert_raise(TypeError) do
          @emitter.scalar(*args)
        end
      end
    end

    def test_start_sequence_arg_error
      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], [], false

      assert_raise(TypeError) do
        @emitter.start_sequence(nil, Object.new, true, 1)
      end

      assert_raise(TypeError) do
        @emitter.start_sequence(nil, nil, true, :foo)
      end
    end

    def test_invalid_event
      omit 'libyaml backend only' unless libyaml?

      invalid = "\xFF"

      bad_calls = [
        ->(e) { e.scalar(invalid, nil, nil, false, true, 1) },
        ->(e) { e.scalar('x', invalid, nil, false, true, 1) },
        ->(e) { e.scalar('x', nil, invalid, false, true, 1) },
        ->(e) { e.start_sequence(invalid, nil, false, 1) },
        ->(e) { e.start_sequence(nil, invalid, false, 1) },
        ->(e) { e.start_mapping(invalid, nil, false, 1) },
        ->(e) { e.start_mapping(nil, invalid, false, 1) },
        ->(e) { e.alias(invalid) },
      ]

      bad_calls.each do |bad_call|
        out = StringIO.new(''.dup)
        emitter = Psych::Emitter.new out
        emitter.start_stream Psych::Nodes::Stream::UTF8
        emitter.start_document [], [], true
        # Emit a valid event that allocates memory (its anchor and tag).
        emitter.start_sequence 'anchor', 'tag:example.com,2000:seq', false, 1

        assert_raise(RuntimeError) { bad_call.call(emitter) }
      end
    end

    def test_invalid_tag_directive
      omit 'libyaml backend only' unless libyaml?

      invalid = "\xFF"

      @emitter.start_stream Psych::Nodes::Stream::UTF8
      assert_raise(RuntimeError) do
        @emitter.start_document [1, 1], [[invalid, 'tag:x']], false
      end
    end

    def test_resizing_tags
      @emitter.start_stream Psych::Nodes::Stream::UTF8

      tags = []
      version = [1,1]
      obj = Object.new
      obj.instance_variable_set(:@tags, tags)
      def obj.to_str
        (1..10).map{|x| @tags.push(["AAAA","BBBB"])}
        return "x"
      end

      tags.push([obj, "tag:TALOS"])
      @emitter.start_document(version, tags, 0)
      assert(true)
    end

    def test_style_converted_before_strings
      omit 'libyaml backend only' unless libyaml?

      value = "a" * 4096
      tag = "!" + "t" * 4096
      style = Object.new
      style.define_singleton_method(:to_int) do
        value.replace("b" * 8192)
        tag.replace("!#{"u" * 8192}")
        GC.start
        1
      end

      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], [], true
      @emitter.start_sequence nil, tag, false, style
      @emitter.start_mapping nil, tag, false, style
      @emitter.scalar value, nil, nil, true, false, style
      @emitter.scalar value, nil, nil, true, false, style
      @emitter.end_mapping
      @emitter.end_sequence
      @emitter.end_document true
      @emitter.end_stream

      assert_equal 2, @out.string.scan("!#{"u" * 8192}").size
      assert_equal 2, @out.string.scan("b" * 8192).size
    end

    def test_version_directive_converted_before_tags
      version = []
      handle = Object.new
      handle.define_singleton_method(:to_str) do
        version.replace([1, 1])
        "!a!"
      end

      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document version, [[handle, "tag:a.example,2000:"]], false
      @emitter.scalar "x", nil, nil, true, false, 1
      @emitter.end_document true
      @emitter.end_stream

      assert_not_include @out.string, "%YAML"
    end

    def test_tag_directive_mutated_by_later_to_str
      prefix = "tag:" + "a" * 4000
      handle = Object.new
      handle.define_singleton_method(:to_str) do
        prefix.replace("tag:short")
        Array.new(100) { "tag:other" + "b" * 3990 }
        "!b!"
      end

      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], [["!a!", prefix], [handle, "tag:b.example,2000:"]], false
      @emitter.scalar "x", nil, nil, true, false, 1
      @emitter.end_document true
      @emitter.end_stream

      # Either value of the mutated string is fine; other memory is not.
      assert_match(/^%TAG !a! tag:(short|a{4000})$/, @out.string)
    end

    def test_transcoded_tag_directive_survives_gc
      prefix = "tag:" + "a" * 4000
      handle = Object.new
      handle.define_singleton_method(:to_str) do
        GC.start
        Array.new(100) { "tag:other" + "b" * 3990 }
        "!b!"
      end
      tags = [
        ["!a!".encode("UTF-16LE"), prefix.encode("UTF-16LE")],
        [handle, "tag:b.example,2000:"],
      ]

      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], tags, false
      @emitter.scalar "x", nil, nil, true, false, 1
      @emitter.end_document true
      @emitter.end_stream

      assert_include @out.string, "%TAG !a! #{prefix}\n"
    end

    def test_emitter_survives_compaction
      omit "compaction is not supported" unless GC.respond_to?(:verify_compaction_references)

      emitters = 1.times.map { Psych::Emitter.new(@out) }
      expand = RUBY_VERSION >= "3.2" ? :expand_heap : :double_heap
      GC.verify_compaction_references(expand => true, toward: :empty)

      emitter = emitters.first
      emitter.start_stream Psych::Nodes::Stream::UTF8
      emitter.start_document [], [], true
      emitter.scalar "hello", nil, nil, true, false, Nodes::Scalar::ANY
      emitter.end_document true
      emitter.end_stream

      assert_match(/\Ahello\n/, @out.string)
    end

    def test_initialize_twice
      omit "libyaml backend only" unless libyaml?

      lib = File.expand_path("../../../lib", __FILE__)
      assert_separately(["-I", lib, "-r", "psych"], __FILE__, __LINE__ + 1, <<~'RUBY')
        emitter = Psych::Emitter.new(+"")
        assert_raise_with_message(TypeError, /already initialized/) { emitter.send(:initialize, +"") }
      RUBY
    end

    def test_uninitialized
      omit "libyaml backend only" unless libyaml?

      lib = File.expand_path("../../../lib", __FILE__)
      assert_separately(["-I", lib, "-r", "psych"], __FILE__, __LINE__ + 1, <<~'RUBY')
        emitter = Psych::Emitter.allocate
        assert_raise_with_message(TypeError, /uninitialized/) { emitter.start_stream Psych::Nodes::Stream::UTF8 }
        assert_raise_with_message(TypeError, /uninitialized/) { emitter.end_stream }
      RUBY
    end

    def test_dup_is_uninitialized
      omit "libyaml backend only" unless libyaml?

      lib = File.expand_path("../../../lib", __FILE__)
      assert_separately(["-I", lib, "-r", "psych", "-r", "stringio"], __FILE__, __LINE__ + 1, <<~'RUBY')
        emitter = Psych::Emitter.new(StringIO.new).dup
        assert_raise_with_message(TypeError, /uninitialized/) { emitter.start_stream Psych::Nodes::Stream::UTF8 }
      RUBY
    end

    def test_alias_nil
      omit "C backends only" if RUBY_ENGINE == "jruby"

      lib = File.expand_path("../../../lib", __FILE__)
      assert_separately(["-I", lib, "-r", "psych", "-r", "stringio"], __FILE__, __LINE__ + 1, <<~'RUBY')
        emitter = Psych::Emitter.new(StringIO.new)
        assert_raise(TypeError) { emitter.alias(nil) }
      RUBY
    end

    def test_emit_is_not_reentrant
      pend "Failing on JRuby" if RUBY_PLATFORM =~ /java/

      output = ReentrantOutput.new do |emitter|
        emitter.scalar 'inner', nil, nil, true, false, Nodes::Scalar::ANY
      end
      output.emitter = Psych::Emitter.new output

      emit_scalar_document output.emitter, 'outer'
      emit_scalar_document @emitter, 'outer'

      assert_kind_of Psych::Exception, output.inner_error
      assert_equal @out.string, output.string
    end

    def test_set_indentation_from_write
      omit 'only the libfyaml backend recreates its emitter for new options' unless libfyaml?

      output = ReentrantOutput.new { |emitter| emitter.indentation = 4 }
      output.emitter = Psych::Emitter.new output

      emit_scalar_document output.emitter, 'outer'

      assert_kind_of Psych::Exception, output.inner_error
    end

    def test_emit_after_write_raised
      fail_write = false
      @out.define_singleton_method(:write) do |data|
        raise IOError, 'write failed' if fail_write
        super(data)
      end

      @emitter.start_stream Psych::Nodes::Stream::UTF8
      @emitter.start_document [], [], true
      @emitter.scalar 'foo', nil, nil, true, false, Nodes::Scalar::ANY
      fail_write = true
      assert_raise(IOError) { @emitter.end_document true }
      fail_write = false

      # Whether the stream can be resumed is up to the backend, but the emitter
      # must not keep rejecting calls as if #write were still running.
      begin
        @emitter.end_stream
      rescue RuntimeError => e
        assert_not_kind_of Psych::Exception, e
      end
    end

    private

    def emit_scalar_document emitter, value
      emitter.start_stream Psych::Nodes::Stream::UTF8
      emitter.start_document [], [], true
      emitter.scalar value, nil, nil, true, false, Nodes::Scalar::ANY
      emitter.end_document true
      emitter.end_stream
    end
  end
end
