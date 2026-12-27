# frozen_string_literal: true
# :markup: markdown
# typed: ignore

# This file is responsible for mirroring the API provided by the C extension by
# using FFI to call into the shared library.

require "rbconfig"
require "ffi"

# We want to eagerly load this file if there are Ractors so that it does not get
# autoloaded from within a non-main Ractor.
require "ruby/prism/serialize" if defined?(Ractor)

module Ruby::Prism # :nodoc:
  module LibRubyParser # :nodoc:
    extend FFI::Library

    # Define the library that we will be pulling functions from. Note that this
    # must align with the build shared library from make/rake.
    libprism_in_build = File.expand_path("../../build/libprism.#{RbConfig::CONFIG["SOEXT"]}", __dir__)
    libprism_in_libdir = "#{RbConfig::CONFIG["libdir"]}/prism/libprism.#{RbConfig::CONFIG["SOEXT"]}"

    if File.exist?(libprism_in_build)
      INCLUDE_DIR = File.expand_path("../../include", __dir__)
      ffi_lib libprism_in_build
    else
      INCLUDE_DIR = "#{RbConfig::CONFIG["libdir"]}/prism/include"
      ffi_lib libprism_in_libdir
    end

    # Convert a native C type declaration into a symbol that FFI understands.
    # For example:
    #
    #     const char * -> :pointer
    #     bool         -> :bool
    #     size_t       -> :size_t
    #     void         -> :void
    #
    def self.resolve_type(type, callbacks)
      type = type.strip

      if !type.end_with?("*")
        type.delete_prefix("const ").to_sym
      else
        type = type.delete_suffix("*").rstrip
        callbacks.include?(type.to_sym) ? type.to_sym : :pointer
      end
    end

    # Read through the given header file and find the declaration of each of the
    # given functions. For each one, define a function with the same name and
    # signature as the C function.
    def self.load_exported_functions_from(header, *functions, callbacks)
      File.foreach("#{INCLUDE_DIR}/#{header}") do |line|
        # We only want to attempt to load exported functions.
        next unless line.include?("PRISM_EXPORTED_FUNCTION ")

        # We only want to load the functions that we are interested in.
        next unless functions.any? { |function| line.include?(function) }

        # Strip leading attributes (PRISM_EXPORTED_FUNCTION, PRISM_NODISCARD, etc.)
        line = line.sub(/\A(PRISM_\w+(?:\([^)]*\))?)+/, "")
        # Strip trailing attributes (PRISM_NODISCARD, PRISM_NONNULL(...), etc.)
        line = line.sub(/\)(\s+PRISM_\w+(?:\([^)]*\))?)+\s*;/, ");")

        # Parse the function declaration.
        unless /^(?<return_type>.+) (?<name>\w+)\((?<arg_types>.+)\);$/ =~ line
          raise "Could not parse #{line}"
        end

        # Delete the function from the list of functions we are looking for to
        # mark it as having been found.
        functions.delete(name)

        # Split up the argument types into an array, ensure we handle the case
        # where there are no arguments (by explicit void).
        arg_types = arg_types.split(",").map(&:strip)
        arg_types = [] if arg_types == %w[void]

        # Resolve the type of the argument by dropping the name of the argument
        # first if it is present.
        arg_types.map! { |type| resolve_type(type.sub(/\w+$/, ""), callbacks) }

        # Attach the function using the FFI library.
        attach_function name, arg_types, resolve_type(return_type, [])
      end

      # If we didn't find all of the functions, raise an error.
      raise "Could not find functions #{functions.inspect}" unless functions.empty?
    end

    # JRuby's Windows FFI type table omits uint32_t.
    typedef :uint32, :uint32_t if RUBY_ENGINE == "jruby"

    callback :pm_source_stream_fgets_t, [:pointer, :int, :pointer], :pointer
    callback :pm_source_stream_feof_t, [:pointer], :int
    pm_source_init_result_values = %i[PM_SOURCE_INIT_SUCCESS PM_SOURCE_INIT_ERROR_GENERIC PM_SOURCE_INIT_ERROR_DIRECTORY PM_SOURCE_INIT_ERROR_NON_REGULAR]
    enum :pm_source_init_result_t, pm_source_init_result_values
    enum :pm_string_query_t, [:PM_STRING_QUERY_ERROR_VERSION, -2, :PM_STRING_QUERY_ERROR, -1, :PM_STRING_QUERY_FALSE, :PM_STRING_QUERY_TRUE]
    enum :pm_errors_format_type_t, [:PM_ERRORS_FORMAT_PLAIN, 1, :PM_ERRORS_FORMAT_STYLE, :PM_ERRORS_FORMAT_COLOR]

    # Ractor-safe lookup table for pm_source_init_result_t, since FFI's
    # enum_type accesses module instance variables that are not shareable.
    SOURCE_INIT_RESULT = pm_source_init_result_values.freeze

    load_exported_functions_from(
      "prism/version.h",
      "pm_version",
      "pm_ast_version",
      []
    )

    load_exported_functions_from(
      "prism/serialize.h",
      "pm_serialize_parse",
      "pm_serialize_parse_stream",
      "pm_serialize_parse_comments",
      "pm_serialize_lex",
      "pm_serialize_parse_lex",
      "pm_serialize_parse_success_p",
      "pm_serialize_parse_errors_format",
      []
    )

    load_exported_functions_from(
      "prism/options.h",
      "pm_options_version_supported_p",
      []
    )

    load_exported_functions_from(
      "prism/string_query.h",
      "pm_string_query_local",
      "pm_string_query_constant",
      "pm_string_query_method_name",
      "pm_string_query_keyword",
      []
    )

    load_exported_functions_from(
      "prism/buffer.h",
      "pm_buffer_new",
      "pm_buffer_value",
      "pm_buffer_length",
      "pm_buffer_free",
      []
    )

    load_exported_functions_from(
      "prism/source.h",
      "pm_source_file_new",
      "pm_source_mapped_new",
      "pm_source_stream_new",
      "pm_source_free",
      "pm_source_source",
      "pm_source_length",
      [:pm_source_stream_fgets_t, :pm_source_stream_feof_t]
    )

    # This object represents a pm_buffer_t. We only use it as an opaque pointer,
    # so it doesn't need to know the fields of pm_buffer_t.
    class PrismBuffer # :nodoc:
      attr_reader :pointer

      def initialize(pointer)
        @pointer = pointer
      end

      def value
        LibRubyParser.pm_buffer_value(pointer)
      end

      def length
        LibRubyParser.pm_buffer_length(pointer)
      end

      def read
        value.read_string(length)
      end

      # Initialize a new buffer and yield it to the block. The buffer will be
      # automatically freed when the block returns.
      def self.with
        buffer = LibRubyParser.pm_buffer_new
        raise unless buffer

        begin
          yield new(buffer)
        ensure
          LibRubyParser.pm_buffer_free(buffer)
        end
      end
    end

    # This object represents source code to be parsed. For strings it wraps a
    # pointer directly; for files it uses a pm_source_t under the hood.
    class PrismSource # :nodoc:
      # JRuby opens files through Java and uses UTF-8 filenames on Linux too.
      PLATFORM_EXPECTS_UTF8 =
        RUBY_ENGINE == "jruby" || RbConfig::CONFIG["host_os"].match?(/cygwin|mingw|mswin|darwin/i)

      attr_reader :pointer, :length

      def initialize(pointer, length, from_string)
        @pointer = pointer
        @length = length
        @from_string = from_string
      end

      def read
        raise "should use the original String instead" if @from_string
        @pointer.read_string(@length)
      end

      # Yields a PrismSource backed by the given string to the block.
      def self.with_string(string)
        length = string.bytesize
        # + 1 to never get an address of 0, which pm_parser_init() asserts
        FFI::MemoryPointer.new(:char, length + 1, false) do |pointer|
          pointer.write_string(string)
          # since we have the extra byte we might as well \0-terminate
          pointer.put_char(length, 0)
          return yield new(pointer, length, true)
        end
      end

      # Encode the positional path for the filesystem.
      def self.encode_filepath(filepath)
        raise ArgumentError, "path name contains null byte" if filepath.include?("\0")

        return filepath unless PLATFORM_EXPECTS_UTF8
        return filepath if filepath.encoding == Encoding::ASCII_8BIT || filepath.encoding == Encoding::UTF_8

        filepath.encode(Encoding::UTF_8)
      rescue Encoding::InvalidByteSequenceError, Encoding::UndefinedConversionError, Encoding::ConverterNotFoundError
        # rb_str_encode_ospath uses the original bytes when conversion fails.
        filepath
      end

      # Yields a PrismSource to the given block, backed by a pm_source_t.
      def self.with_file(filepath)
        # JRuby can change its working directory independently of the process.
        # On POSIX, preserve the path bytes and let the OS resolve symlinks and "..".
        native_path = filepath
        if RUBY_ENGINE == "jruby" && !filepath.empty? && !File.absolute_path?(filepath)
          native_path = File::ALT_SEPARATOR ? File.absolute_path(filepath) : Dir.pwd.b.delete_suffix("/") + "/" + filepath.b
        end

        FFI::MemoryPointer.new(:int) do |result_ptr|
          pm_source = LibRubyParser.pm_source_mapped_new(native_path, 0, result_ptr)

          case SOURCE_INIT_RESULT[result_ptr.read_int]
          when :PM_SOURCE_INIT_SUCCESS
            pointer = LibRubyParser.pm_source_source(pm_source)
            length = LibRubyParser.pm_source_length(pm_source)
            return yield new(pointer, length, false)
          when :PM_SOURCE_INIT_ERROR_GENERIC
            raise SystemCallError.new(filepath, FFI.errno)
          when :PM_SOURCE_INIT_ERROR_DIRECTORY
            raise Errno::EISDIR.new(filepath)
          when :PM_SOURCE_INIT_ERROR_NON_REGULAR
            # Fall back to reading the file through Ruby IO for non-regular
            # files (pipes, character devices, etc.)
            return with_string(File.read(filepath)) { |string| yield string }
          else
            raise "Unknown error initializing pm_source_t: #{result_ptr.read_int}"
          end
        ensure
          LibRubyParser.pm_source_free(pm_source) if pm_source && !pm_source.null?
        end
      end
    end
  end

  # Mark the LibRubyParser module as private as it should only be called through
  # the prism module.
  private_constant :LibRubyParser

  # The version constant is set by reading the result of calling pm_version.
  VERSION = LibRubyParser.pm_version.read_string.freeze

  # The compatibility version for syntax tree structure and node ID assignment.
  AST_VERSION = LibRubyParser.pm_ast_version

  class << self
    # Mirror the Ruby::Prism.dump API by using the serialization API.
    def dump(source, **options)
      with_string_options(source, options) { |string, serialized| dump_common(string, serialized) }
    end

    # Mirror the Ruby::Prism.dump_file API by using the serialization API.
    def dump_file(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| dump_common(string, serialized) }
    end

    # Mirror the Ruby::Prism.lex API by using the serialization API.
    def lex(code, **options)
      with_string_options(code, options) { |string, serialized| lex_common(string, code, serialized) }
    end

    # Mirror the Ruby::Prism.lex_file API by using the serialization API.
    def lex_file(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| lex_common(string, string.read, serialized) }
    end

    # Mirror the Ruby::Prism.parse API by using the serialization API.
    def parse(code, **options)
      with_string_options(code, options) { |string, serialized| parse_common(string, code, serialized) }
    end

    # Mirror the Ruby::Prism.parse_file API by using the serialization API. This uses
    # native strings instead of Ruby strings because it allows us to use mmap
    # when it is available.
    def parse_file(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| parse_common(string, string.read, serialized) }
    end

    # Mirror the Ruby::Prism.parse_stream API by using the serialization API.
    def parse_stream(stream, **options)
      serialized = serialize_options(options)

      LibRubyParser::PrismBuffer.with do |buffer|
        # The largest number of bytes a single character can occupy in any
        # encoding Ruby supports. IO#gets(limit) may return up to
        # (max_enc_len - 1) bytes more than requested to avoid splitting a
        # multi-byte character, so we reserve that much headroom (plus the NUL
        # terminator) to guarantee the result fits in the caller's buffer. This
        # mirrors MAX_ENC_LEN in ext/prism/extension.c.
        max_enc_len = 6

        source = +""
        callback = -> (string, size, _) {
          raise "Expected size to be > #{max_enc_len}, got: #{size}" if size <= max_enc_len

          line = String.try_convert(stream.gets(size - max_enc_len))
          if !line.nil?
            # A misbehaving `gets` may ignore the limit; never write past the
            # buffer (one byte is reserved for the NUL terminator).
            line = line.byteslice(0, size - 1) if line.bytesize > size - 1
            source << line
            string.write_string("#{line}\x00", line.bytesize + 1)
          end
        }

        eof_callback = -> (_) { stream.eof?  }

        pm_source = LibRubyParser.pm_source_stream_new(nil, callback, eof_callback)
        begin
          LibRubyParser.pm_serialize_parse_stream(buffer.pointer, pm_source, serialized.bytes)
          result = Ruby::Prism.load(source, buffer.read, serialized.freeze_result)

          if serialized.error_format && result.failure?
            LibRubyParser::PrismSource.with_string(source) do |string|
              raise_error(string, serialized)
            end
          end

          result
        ensure
          LibRubyParser.pm_source_free(pm_source) if pm_source && !pm_source.null?
        end
      end
    end

    # Mirror the Ruby::Prism.parse_comments API by using the serialization API.
    def parse_comments(code, **options)
      with_string_options(code, options) { |string, serialized| parse_comments_common(string, code, serialized) }
    end

    # Mirror the Ruby::Prism.parse_file_comments API by using the serialization
    # API. This uses native strings instead of Ruby strings because it allows us
    # to use mmap when it is available.
    def parse_file_comments(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| parse_comments_common(string, string.read, serialized) }
    end

    # Mirror the Ruby::Prism.parse_lex API by using the serialization API.
    def parse_lex(code, **options)
      with_string_options(code, options) { |string, serialized| parse_lex_common(string, code, serialized) }
    end

    # Mirror the Ruby::Prism.parse_lex_file API by using the serialization API.
    def parse_lex_file(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| parse_lex_common(string, string.read, serialized) }
    end

    # Mirror the Ruby::Prism.parse_success? API by using the serialization API.
    def parse_success?(code, **options)
      with_string_options(code, options) { |string, serialized| parse_file_success_common(string, serialized) }
    end

    # Mirror the Ruby::Prism.parse_failure? API by using the serialization API.
    def parse_failure?(code, **options)
      !parse_success?(code, **options)
    end

    # Mirror the Ruby::Prism.parse_file_success? API by using the serialization API.
    def parse_file_success?(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| parse_file_success_common(string, serialized) }
    end

    # Mirror the Ruby::Prism.parse_file_failure? API by using the serialization API.
    def parse_file_failure?(filepath, **options)
      !parse_file_success?(filepath, **options)
    end

    # Mirror the Ruby::Prism.profile API by using the serialization API.
    def profile(source, **options)
      with_string_options(source, options) { |string, serialized| profile_common(string, serialized) }
    end

    # Mirror the Ruby::Prism.profile_file API by using the serialization API.
    def profile_file(filepath, **options)
      with_file_options(filepath, options) { |string, serialized| profile_common(string, serialized) }
    end

    private

    def with_string_options(source, options)
      check_option_type(source, String)
      serialized = serialize_options(options)
      LibRubyParser::PrismSource.with_string(source) { |string| yield string, serialized }
    end

    def with_file_options(path, options)
      filepath = String.new(File.path(path))
      ospath = LibRubyParser::PrismSource.encode_filepath(filepath)
      serialized = serialize_options(options, filepath)
      LibRubyParser::PrismSource.with_file(ospath) { |string| yield string, serialized }
    end

    def profile_common(string, serialized) # :nodoc:
      raise_error(string, serialized) if serialized.error_format

      LibRubyParser::PrismBuffer.with do |buffer|
        LibRubyParser.pm_serialize_parse(buffer.pointer, string.pointer, string.length, serialized.bytes)
        nil
      end
    end

    def serialize_parse(string, bytes)
      LibRubyParser::PrismBuffer.with do |buffer|
        LibRubyParser.pm_serialize_parse(buffer.pointer, string.pointer, string.length, bytes)
        buffer.read
      end
    end

    def dump_common(string, serialized) # :nodoc:
      raise_error(string, serialized) if serialized.error_format

      dumped = serialize_parse(string, serialized.bytes)
      dumped.freeze if serialized.freeze_result
      dumped
    end

    def lex_common(string, code, serialized) # :nodoc:
      LibRubyParser::PrismBuffer.with do |buffer|
        LibRubyParser.pm_serialize_lex(buffer.pointer, string.pointer, string.length, serialized.bytes)
        result = Serialize.load_lex(code, buffer.read, serialized.freeze_result)

        raise_error(string, serialized) if serialized.error_format && result.failure?
        result
      end
    end

    def parse_common(string, code, serialized) # :nodoc:
      dumped = serialize_parse(string, serialized.bytes)
      result = Serialize.load_parse(code, dumped, serialized.freeze_result)

      raise_error(string, serialized) if serialized.error_format && result.failure?
      result
    end

    def parse_comments_common(string, code, serialized) # :nodoc:
      raise_error(string, serialized) if serialized.error_format

      LibRubyParser::PrismBuffer.with do |buffer|
        LibRubyParser.pm_serialize_parse_comments(buffer.pointer, string.pointer, string.length, serialized.bytes)
        Serialize.load_parse_comments(code, buffer.read, serialized.freeze_result)
      end
    end

    def parse_lex_common(string, code, serialized) # :nodoc:
      LibRubyParser::PrismBuffer.with do |buffer|
        LibRubyParser.pm_serialize_parse_lex(buffer.pointer, string.pointer, string.length, serialized.bytes)
        result = Serialize.load_parse_lex(code, buffer.read, serialized.freeze_result)

        raise_error(string, serialized) if serialized.error_format && result.failure?
        result
      end
    end

    def parse_file_success_common(string, serialized) # :nodoc:
      success = LibRubyParser.pm_serialize_parse_success_p(string.pointer, string.length, serialized.bytes)

      raise_error(string, serialized) if serialized.error_format && !success
      success
    end

    # Return the format for errors, or nil if raising is disabled.
    def raise_error_format_type(value) # :nodoc:
      case value
      when nil
        nil
      when true
        # When given true, mirror the behavior of CRuby itself: color when
        # $stderr is a terminal (unless NO_COLOR is set), bold styling when
        # NO_COLOR is set, plain otherwise. This policy is duplicated in
        # ext/prism/extension.c (build_options_i) and the two must stay in
        # sync.
        if $stderr.respond_to?(:tty?) && $stderr.tty?
          no_color = ENV["NO_COLOR"]
          (no_color.nil? || no_color.empty?) ? :PM_ERRORS_FORMAT_COLOR : :PM_ERRORS_FORMAT_STYLE
        else
          :PM_ERRORS_FORMAT_PLAIN
        end
      when :plain
        :PM_ERRORS_FORMAT_PLAIN
      when :style
        :PM_ERRORS_FORMAT_STYLE
      when :color
        :PM_ERRORS_FORMAT_COLOR
      when Symbol
        raise ArgumentError, "invalid raise_error value: #{value}"
      else
        raise TypeError, "wrong argument type #{value.class} (expected Symbol)"
      end
    end

    # Parse the given source and format any errors that are encountered into
    # an appropriate exception, then raise it. If the source parses without
    # any errors, then return nil.
    def raise_error(string, serialized) # :nodoc:
      LibRubyParser::PrismBuffer.with do |buffer|
        level = LibRubyParser.pm_serialize_parse_errors_format(buffer.pointer, string.pointer, string.length, serialized.bytes, serialized.error_format)
        return if level == -1

        encoding_name, _, message = buffer.read.partition("\0")

        case level
        when 0 # syntax
          error = SyntaxError.new(message.force_encoding(encoding_name))
          error.instance_variable_set(:@path, serialized.filepath)
          raise error
        when 1 # argument
          raise ArgumentError, message.force_encoding(encoding_name)
        when 2 # load
          error = LoadError.new(message.force_encoding(Encoding.find("locale")))
          error.instance_variable_set(:@path, nil)
          raise error
        when 3 # stack
          raise SystemStackError, message.force_encoding(encoding_name)
        when 4 # encoding compatibility
          raise Encoding::CompatibilityError, message.force_encoding(encoding_name)
        else
          raise "Unknown error level: #{level}"
        end
      end
    end

    # Return the value that should be dumped for the command_line option.
    def dump_options_command_line(command_line)
      command_line.each_char.inject(0) do |value, char|
        case char
        when "a" then value | 0b000001
        when "e" then value | 0b000010
        when "l" then value | 0b000100
        when "n" then value | 0b001000
        when "p" then value | 0b010000
        when "x" then value | 0b100000
        else raise ArgumentError, "invalid command_line option: #{char}"
        end
      end
    end

    # Return the value that should be dumped for the version option.
    def dump_options_version(version)
      case version
      when "current"
        version_string_to_number(RUBY_VERSION) || raise(CurrentVersionError, RUBY_VERSION)
      when "latest"
        0 # Handled in pm_parser_init
      when "nearest", nil
        dump = version_string_to_number(RUBY_VERSION)
        return dump if dump
        if RUBY_VERSION < "3.3"
          version_string_to_number("3.3")
        else
          0 # Handled in pm_parser_init
        end
      else
        version_string_to_number(version) || raise(ArgumentError, "invalid version: #{version}")
      end
    end

    # Converts a version string like "4.0.0" or "4.0" into a number.
    # Returns nil if the version is unknown.
    def version_string_to_number(version)
      case version
      when /\A3\.3(\.\d+)?\z/
        1
      when /\A3\.4(\.\d+)?\z/
        2
      when /\A3\.5(\.\d+)?\z/, /\A4\.0(\.\d+)?\z/
        3
      when /\A4\.1(\.\d+)?\z/
        4
      when /\A4\.2(\.\d+)?\z/
        5
      end
    end

    def check_option_type(value, type)
      unless type === value
        actual = Kernel.instance_method(:class).bind_call(value)
        raise TypeError, "wrong argument type #{actual} (expected #{type})"
      end
      value
    end

    def option_string_bytes(value)
      String.instance_method(:b).bind_call(check_option_type(value, String))
    end

    def options_line(value)
      line =
        if Integer === value
          value
        elsif Integer.respond_to?(:try_convert)
          Integer.try_convert(value)
        elsif Kernel.instance_method(:respond_to?).bind_call(value, :to_int, true) # Ruby < 3.1
          value.__send__(:to_int)
        end

      if nil.equal?(line)
        actual = Kernel.instance_method(:class).bind_call(value)
        raise TypeError, "no implicit conversion of #{actual} into Integer"
      end

      check_option_type(line, Integer)
      raise RangeError, "line number out of range: #{line}" unless (-2**31...2**31).cover?(line)

      line
    end

    def dump_options_scopes(scopes)
      scopes = Array.new(check_option_type(scopes, Array))
      bytes = [scopes.length].pack("L")

      scopes.each do |scope|
        forwarding = 0

        case scope
        when Array
          locals = scope
        when Scope
          locals = check_option_type(Scope.instance_method(:locals).bind_call(scope), Array)
          names = check_option_type(Scope.instance_method(:forwarding).bind_call(scope), Array)

          Array.new(names).each do |forward|
            check_option_type(forward, Symbol)

            case forward
            when :*     then forwarding |= 0x1
            when :**    then forwarding |= 0x2
            when :&     then forwarding |= 0x4
            when :"..." then forwarding |= 0x8
            else raise ArgumentError, "invalid forwarding value: #{forward}"
            end
          end
        else
          raise TypeError, "wrong argument type #{scope.class} (expected Array or Ruby::Prism::Scope)"
        end

        locals = Array.new(locals)
        bytes << [locals.length, forwarding].pack("LC")

        locals.each do |local|
          name = check_option_type(local, Symbol).to_s
          bytes << [name.bytesize, name].pack("La*")
        end
      end

      bytes
    end

    SerializedOptions = Struct.new(:bytes, :error_format, :filepath, :freeze_result)
    private_constant :SerializedOptions

    # Convert each option when it is visited, just as build_options_i does in
    # the native extension. The wire format has its own fixed field order.
    def serialize_options(options, filepath = nil)
      line = 1
      encoding = ""
      encoding_locked = 0
      frozen_string_literal = 0
      command_line = 0
      version = nil
      main_script = 0
      partial_script = 0
      freeze_result = false
      attach_comments = 0
      scopes = nil
      format_type = nil

      options.each do |key, value|
        case key
        when :filepath
          unless nil.equal?(value)
            check_option_type(value, String)
            filepath ||= value
          end
        when :line
          line = options_line(value) unless nil.equal?(value)
        when :encoding
          if false.equal?(value)
            encoding_locked = 1
          elsif !nil.equal?(value)
            encoding = Encoding.find(value)
            raise ArgumentError, "unknown encoding name - #{value}" unless encoding
            raise ArgumentError, "invalid source encoding" unless encoding.ascii_compatible?
            encoding = encoding.name
          end
        when :frozen_string_literal
          frozen_string_literal = value ? 1 : -1 unless nil.equal?(value)
        when :command_line
          command_line = dump_options_command_line(option_string_bytes(value)) unless nil.equal?(value)
        when :version
          version = dump_options_version(option_string_bytes(value)) unless nil.equal?(value)
        when :scopes
          scopes = dump_options_scopes(value) unless nil.equal?(value)
        when :raise_error
          format_type = raise_error_format_type(value)
        when :main_script
          main_script = value ? 1 : 0
        when :partial_script
          partial_script = value ? 1 : 0
        when :freeze
          freeze_result = value ? true : false
        when :attach_comments
          attach_comments = value ? 1 : 0
        else
          check_option_type(key, Symbol)
          raise ArgumentError, "unknown keyword: #{key}"
        end
      end

      # Option conversions may have changed the filepath. Snapshot it now with
      # String.new so packing uses the built-in bytesize even if the caller's
      # String subclass overrides it.
      bytes =
        if filepath
          filepath = String.new(filepath)
          filepath_encoding = filepath.encoding
          name = filepath_encoding.name
          [filepath.bytesize, filepath, 1, name.bytesize, name, filepath_encoding.ascii_compatible? ? 1 : 0].pack("L a* C L a* C")
        else
          [0, 0].pack("L C")
        end

      bytes << [
        line,
        encoding.bytesize,
        encoding,
        frozen_string_literal,
        command_line,
        version || dump_options_version(nil),
        encoding_locked,
        main_script,
        partial_script,
        freeze_result ? 1 : 0,
        attach_comments
      ].pack("l L a* c C7")

      bytes << (scopes || [0].pack("L"))
      SerializedOptions.new(bytes, format_type, filepath || "", freeze_result)
    end
  end

  # Here we are going to patch StringQuery to put in the class-level methods so
  # that it can maintain a consistent interface
  class StringQuery # :nodoc:
    class << self
      # Mirrors the C extension's StringQuery::local? method.
      def local?(string, version: nil)
        version = query_version(version)
        encoding = string.encoding.name
        result = LibRubyParser.pm_string_query_local(string, string.bytesize, encoding, encoding.bytesize, version, version ? version.bytesize : 0)
        query_result(result, version)
      end

      # Mirrors the C extension's StringQuery::constant? method.
      def constant?(string, version: nil)
        version = query_version(version)
        encoding = string.encoding.name
        result = LibRubyParser.pm_string_query_constant(string, string.bytesize, encoding, encoding.bytesize, version, version ? version.bytesize : 0)
        query_result(result, version)
      end

      # Mirrors the C extension's StringQuery::method_name? method.
      def method_name?(string, version: nil)
        version = query_version(version)
        encoding = string.encoding.name
        result = LibRubyParser.pm_string_query_method_name(string, string.bytesize, encoding, encoding.bytesize, version, version ? version.bytesize : 0)
        query_result(result, version)
      end

      # Mirrors the C extension's StringQuery::keyword? method.
      def keyword?(string, version: nil)
        version = query_version(version)
        encoding = string.encoding.name
        result = LibRubyParser.pm_string_query_keyword(string, string.bytesize, encoding, encoding.bytesize, version, version ? version.bytesize : 0)
        query_result(result, version)
      end

      private

      # Read the version option of a string query the way the version option
      # of the parse methods reads it. The nearest version is the running Ruby
      # if prism supports it, 3.3 for an older Ruby, and otherwise the latest
      # (nil). The current version is the running Ruby, which prism must
      # support. Any other version is passed on as it is, and the query itself
      # checks it.
      def query_version(version)
        case version
        when nil, "nearest"
          if running_version_supported?
            RUBY_VERSION
          elsif RUBY_VERSION < "3.3"
            "3.3"
          end
        when "current"
          raise CurrentVersionError, RUBY_VERSION unless running_version_supported?
          RUBY_VERSION
        else
          version = String.try_convert(version) || raise(TypeError, "no implicit conversion of #{version.class} into String")
          raise ArgumentError, "string contains null byte" if version.include?("\0")
          version
        end
      end

      # Return true if prism supports the version of the running Ruby.
      def running_version_supported?
        LibRubyParser.pm_options_version_supported_p(RUBY_VERSION, RUBY_VERSION.bytesize)
      end

      # Convert a string query result to a Ruby boolean.
      def query_result(result, version)
        case result
        when :PM_STRING_QUERY_ERROR_VERSION
          raise ArgumentError, "invalid version: #{version}"
        when :PM_STRING_QUERY_ERROR
          raise ArgumentError, "Invalid or non ascii-compatible encoding"
        when :PM_STRING_QUERY_FALSE
          false
        when :PM_STRING_QUERY_TRUE
          true
        end
      end
    end
  end
end
