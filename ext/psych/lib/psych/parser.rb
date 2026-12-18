# frozen_string_literal: true
require_relative 'syntax_error'

module Psych
  ###
  # YAML event parser class.  This class parses a YAML document and calls
  # events on the handler that is passed to the constructor.  The events can
  # be used for things such as constructing a YAML AST or deserializing YAML
  # documents.  It can even be fed back to Psych::Emitter to emit the same
  # document that was parsed.
  #
  # See Psych::Handler for documentation on the events that Psych::Parser emits.
  #
  # Here is an example that prints out ever scalar found in a YAML document:
  #
  #   # Handler for detecting scalar values
  #   class ScalarHandler < Psych::Handler
  #     def scalar value, anchor, tag, plain, quoted, style
  #       puts value
  #     end
  #   end
  #
  #   parser = Psych::Parser.new(ScalarHandler.new)
  #   parser.parse(yaml_document)
  #
  # Here is an example that feeds the parser back in to Psych::Emitter.  The
  # YAML document is read from STDIN and written back out to STDERR:
  #
  #   parser = Psych::Parser.new(Psych::Emitter.new($stderr))
  #   parser.parse($stdin)
  #
  # Psych uses Psych::Parser in combination with Psych::TreeBuilder to
  # construct an AST of the parsed YAML document.

  class Parser
    class Mark < Struct.new(:index, :line, :column)
    end

    # The handler on which events will be called
    attr_accessor :handler

    # Set the encoding for this parser to +encoding+
    attr_writer :external_encoding

    ###
    # Creates a new Psych::Parser instance with +handler+.  YAML events will
    # be called on +handler+.  See Psych::Parser for more details.

    def initialize handler = Handler.new
      @handler = handler
      @external_encoding = ANY
    end

    ###
    # call-seq:
    #    parser.parse(yaml)
    #
    # Parse the YAML document contained in +yaml+.  Events will be called on
    # the handler set on the parser instance.
    #
    # See Psych::Parser and Psych::Parser#handler

    def parse yaml, path = yaml.respond_to?(:path) ? yaml.path : "<unknown>"
      if @parsing
        raise Psych::Exception, "parser is already parsing, it cannot be reused from a handler callback"
      end

      @parsing = true
      begin
        parse_events @handler, strip_bom(yaml), path
      ensure
        @parsing = false
      end
      self
    end

    if private_method_defined?(:_native_parse)
      # JRuby drives the handler from its own parser.
      private def parse_events handler, yaml, path
        _native_parse handler, yaml, path
      end
    else
      ###
      # call-seq:
      #    parser.mark # => #<Psych::Parser::Mark>
      #
      # Returns a Psych::Parser::Mark object that contains line, column, and
      # index information.

      def mark
        Mark.new _mark_index, _mark_line, _mark_column
      end

      private_constant :INPUT_ACCEPTED, :INPUT_UNSUPPORTED,
        :EVENT_SYNTAX_ERROR, :EVENT_STREAM_START, :EVENT_STREAM_END,
        :EVENT_DOCUMENT_START, :EVENT_DOCUMENT_END,
        :EVENT_ALIAS, :EVENT_SCALAR,
        :EVENT_SEQUENCE_START, :EVENT_SEQUENCE_END,
        :EVENT_MAPPING_START, :EVENT_MAPPING_END

      private

      # The extension is a cursor over the events.  This loop moves it along,
      # reads what each event carries, and hands that to the handler.
      def parse_events handler, yaml, path
        internal = Encoding.default_internal
        handler = Transcoder.new(handler, internal) if internal && internal != Encoding::UTF_8

        set_input yaml

        while true
          type = _next_event

          if type == EVENT_SYNTAX_ERROR
            raise SyntaxError.new(path, _error_line, _error_column, _error_offset,
                                  _error_problem, _error_context)
          end

          handler.event_location _start_line, _start_column, _end_line, _end_column

          case type
          when EVENT_SCALAR
            handler.scalar _scalar_value, _scalar_anchor, _scalar_tag,
                           _scalar_plain_implicit, _scalar_quoted_implicit, _scalar_style
          when EVENT_MAPPING_START
            handler.start_mapping _mapping_anchor, _mapping_tag, _mapping_implicit, _mapping_style
          when EVENT_MAPPING_END
            handler.end_mapping
          when EVENT_SEQUENCE_START
            handler.start_sequence _sequence_anchor, _sequence_tag, _sequence_implicit, _sequence_style
          when EVENT_SEQUENCE_END
            handler.end_sequence
          when EVENT_ALIAS
            handler.alias _alias_anchor
          when EVENT_DOCUMENT_START
            handler.start_document document_version, document_tag_directives, _document_start_implicit
          when EVENT_DOCUMENT_END
            handler.end_document _document_end_implicit
          when EVENT_STREAM_START
            handler.start_stream _stream_encoding
          when EVENT_STREAM_END
            handler.end_stream
            break
          else
            handler.empty
            break
          end
        end
      end

      # The extension hands out UTF-8.  When there is an
      # Encoding.default_internal the handler gets its strings in that.
      class Transcoder
        def initialize handler, encoding
          @handler = handler
          @encoding = encoding
        end

        def event_location start_line, start_column, end_line, end_column
          @handler.event_location start_line, start_column, end_line, end_column
        end

        def start_stream encoding
          @handler.start_stream encoding
        end

        def start_document version, tag_directives, implicit
          tag_directives = tag_directives.map do |handle, prefix|
            [transcode(handle), transcode(prefix)]
          end
          @handler.start_document version, tag_directives, implicit
        end

        def end_document implicit
          @handler.end_document implicit
        end

        def alias anchor
          @handler.alias transcode(anchor)
        end

        def scalar value, anchor, tag, plain, quoted, style
          @handler.scalar transcode(value), transcode(anchor), transcode(tag), plain, quoted, style
        end

        def start_sequence anchor, tag, implicit, style
          @handler.start_sequence transcode(anchor), transcode(tag), implicit, style
        end

        def end_sequence
          @handler.end_sequence
        end

        def start_mapping anchor, tag, implicit, style
          @handler.start_mapping transcode(anchor), transcode(tag), implicit, style
        end

        def end_mapping
          @handler.end_mapping
        end

        def empty
          @handler.empty
        end

        def end_stream
          @handler.end_stream
        end

        private

        def transcode string
          return unless string
          return string.force_encoding(@encoding) if @encoding == Encoding::BINARY

          string.encode @encoding
        end
      end
      private_constant :Transcoder

      def document_version
        _document_has_version ? [_document_version_major, _document_version_minor] : []
      end

      def document_tag_directives
        Array.new(_document_tag_directive_count) do |i|
          [_document_tag_directive_handle(i), _document_tag_directive_prefix(i)]
        end
      end

      def set_input yaml
        if yaml.respond_to?(:read)
          # A backend that cannot stream the encoding wants the input whole.
          accepted?(_set_io(yaml, io_encoding(yaml))) or
            set_string(String.try_convert(yaml.read) || "")
        else
          string = String.try_convert(yaml)
          unless string
            name = yaml.nil? || true == yaml || false == yaml ? yaml.inspect : yaml.class
            raise TypeError, "no implicit conversion of #{name} into String"
          end
          set_string string
        end
      end

      # The bytes of a binary String are read as UTF-8.
      STRING_ENCODINGS = {
        Encoding::UTF_8 => UTF8,
        Encoding::US_ASCII => UTF8,
        Encoding::BINARY => UTF8,
        Encoding::UTF_16LE => UTF16LE,
        Encoding::UTF_16BE => UTF16BE,
      }.freeze
      private_constant :STRING_ENCODINGS

      # The backend reads the String as it is given, and refuses an encoding
      # it cannot read.  Anything else is transcoded to UTF-8 first.
      def set_string string
        encoding = STRING_ENCODINGS[string.encoding]
        return if encoding && accepted?(_set_string(frozen(string), encoding))

        accepted?(_set_string(frozen(string.encode(Encoding::UTF_8)), UTF8)) or
          raise Psych::Exception, "the parser cannot read UTF-8"
      end

      def accepted? status
        return true if status == INPUT_ACCEPTED
        return false if status == INPUT_UNSUPPORTED

        raise Psych::Exception, "could not set the parser input"
      end

      # The backend keeps a pointer into the String for the whole parse, so it
      # only takes one that cannot change underneath it.
      def frozen string
        string.frozen? ? string : string.dup.freeze
      end

      def io_encoding io
        encoding = io.external_encoding
        encoding = begin
          Encoding.find(encoding)
        rescue ArgumentError, TypeError
          nil
        end

        case encoding
        when Encoding::UTF_8, Encoding::US_ASCII then UTF8
        when Encoding::UTF_16LE then UTF16LE
        when Encoding::UTF_16BE then UTF16BE
        else ANY
        end
      end
    end

    private

    BOM = {
      Encoding::UTF_8 => "\u{FEFF}".freeze,
      Encoding::UTF_16LE => "\u{FEFF}".encode(Encoding::UTF_16LE).freeze,
      Encoding::UTF_16BE => "\u{FEFF}".encode(Encoding::UTF_16BE).freeze,
      Encoding::UTF_32LE => "\u{FEFF}".encode(Encoding::UTF_32LE).freeze,
      Encoding::UTF_32BE => "\u{FEFF}".encode(Encoding::UTF_32BE).freeze,
    }.freeze
    private_constant :BOM

    # libyaml only skips a leading byte order mark when it detects the stream
    # encoding by itself.  Psych passes the encoding explicitly whenever it is
    # known, and on that path libyaml counts the BOM as a first-line character,
    # which shifts the column of every token on the first line and silently
    # terminates a block mapping at the second line [Bug #13615].
    def strip_bom yaml
      if String === yaml
        bom = BOM[yaml.encoding]
        # delete_prefix copies even when there is no prefix, so keep the guard.
        return yaml.delete_prefix(bom) if bom && yaml.start_with?(bom)
      elsif yaml.respond_to?(:read) && yaml.respond_to?(:external_encoding) &&
            yaml.respond_to?(:pos) && yaml.respond_to?(:seek)
        bom = BOM[yaml.external_encoding]
        skip_io_bom yaml, bom.b if bom
      end
      yaml
    end

    def skip_io_bom io, bom
      begin
        pos = io.pos
      rescue SystemCallError, IOError
        return # Not seekable; nothing has been consumed yet.
      end
      head = io.read(bom.bytesize)
      io.seek(pos, IO::SEEK_SET) if head && head.b != bom
    end
  end
end
