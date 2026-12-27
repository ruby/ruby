# frozen_string_literal: true

module Psych
  ###
  # Psych::Emitter writes YAML events to an IO.  It takes the events
  # documented in Psych::Handler, and can be handed to Psych::Parser to write
  # back out the document being parsed.
  #
  # The extension emits the events and checks the types of what it is given.
  # This class hands strings down to it as UTF-8.

  class Emitter < Psych::Handler
    ###
    # call-seq: Psych::Emitter.new(io, options = Psych::Emitter::OPTIONS)
    #
    # Create a new Psych::Emitter that writes to +io+.

    def initialize io, options = nil
      if options
        width = options.line_width
        indentation = options.indentation
        canonical = options.canonical
      end

      # Raises when already initialized, before any option changes.
      _set_output io

      if options
        _set_line_width width
        _set_indentation indentation
        _set_canonical canonical
      end
    end

    ###
    # call-seq: emitter.start_stream(encoding)
    #
    # Start a stream emission with +encoding+
    #
    # See Psych::Handler#start_stream

    def start_stream encoding
      _start_stream encoding
      self
    end

    ###
    # call-seq: emitter.end_stream
    #
    # End a stream emission
    #
    # See Psych::Handler#end_stream

    def end_stream
      _end_stream
      self
    end

    ###
    # call-seq: emitter.start_document(version, tags, implicit)
    #
    # Start a document emission with YAML +version+, +tags+, and an +implicit+
    # start.
    #
    # See Psych::Handler#start_document

    def start_document version, tags, implicit
      # Taken before converting the tags, whose to_str could change it.
      version = version.dup if Array === version

      directives = []
      if tags
        check_type tags, Array
        tags.each do |tuple|
          check_type tuple, Array
          raise RuntimeError, "tag tuple must be of length 2" if tuple.length < 2

          directives << utf8(string_value(tuple[0])) << utf8(string_value(tuple[1]))
        end
      end

      _start_document version, directives, implicit
      self
    end

    ###
    # call-seq: emitter.end_document(implicit)
    #
    # End a document emission with an +implicit+ ending.
    #
    # See Psych::Handler#end_document

    def end_document implicit
      _end_document implicit
      self
    end

    ###
    # call-seq: emitter.scalar(value, anchor, tag, plain, quoted, style)
    #
    # Emit a scalar with +value+, +anchor+, +tag+, and a +plain+ or +quoted+
    # string type with +style+.
    #
    # See Psych::Handler#scalar

    def scalar value, anchor, tag, plain, quoted, style
      value = utf8(value) unless String === value && Encoding::UTF_8 == value.encoding
      _scalar value, anchor && utf8(anchor), tag && utf8(tag), plain, quoted, style
      self
    end

    ###
    # call-seq: emitter.start_sequence(anchor, tag, implicit, style)
    #
    # Start emitting a sequence with +anchor+, a +tag+, +implicit+ sequence
    # start and end, along with +style+.
    #
    # See Psych::Handler#start_sequence

    def start_sequence anchor, tag, implicit, style
      _start_sequence anchor && utf8(anchor), tag && utf8(tag), implicit, style
      self
    end

    ###
    # call-seq: emitter.end_sequence
    #
    # End sequence emission.
    #
    # See Psych::Handler#end_sequence

    def end_sequence
      _end_sequence
      self
    end

    ###
    # call-seq: emitter.start_mapping(anchor, tag, implicit, style)
    #
    # Start emitting a YAML map with +anchor+, +tag+, an +implicit+ start
    # and end, and +style+.
    #
    # See Psych::Handler#start_mapping

    def start_mapping anchor, tag, implicit, style
      _start_mapping anchor && utf8(anchor), tag && utf8(tag), implicit, style
      self
    end

    ###
    # call-seq: emitter.end_mapping
    #
    # Emit the end of a mapping.
    #
    # See Psych::Handler#end_mapping

    def end_mapping
      _end_mapping
      self
    end

    ###
    # call-seq: emitter.alias(anchor)
    #
    # Emit an alias with +anchor+.
    #
    # See Psych::Handler#alias

    def alias anchor
      _alias utf8(anchor)
      self
    end

    ###
    # call-seq: emitter.canonical
    #
    # Get the output style, canonical or not.

    def canonical
      _canonical
    end

    ###
    # call-seq: emitter.canonical = true
    #
    # Set the output style to canonical, or not.

    def canonical= style
      _set_canonical style
    end

    ###
    # call-seq: emitter.indentation
    #
    # Get the indentation level.

    def indentation
      _indentation
    end

    ###
    # call-seq: emitter.indentation = level
    #
    # Set the indentation level to +level+.  The level must be less than 10 and
    # greater than 1.

    def indentation= level
      _set_indentation level
    end

    ###
    # call-seq: emitter.line_width
    #
    # Get the preferred line width.

    def line_width
      _line_width
    end

    ###
    # call-seq: emitter.line_width = width
    #
    # Set the preferred line with to +width+.

    def line_width= width
      _set_line_width width
    end

    private

    def check_type value, klass
      return if klass === value

      raise TypeError, "wrong argument type #{type_name(value)} (expected #{klass})"
    end

    def string_value value
      String.try_convert(value) or
        raise TypeError, "no implicit conversion of #{type_name(value)} into String"
    end

    def type_name value
      value.nil? || true == value || false == value ? value.inspect : value.class
    end

    # Anything that is not a String, or cannot be converted, goes down as it
    # is, and the extension raises if it has the wrong type.
    def utf8 string
      return string unless String === string && string.encoding != Encoding::UTF_8

      string.encode Encoding::UTF_8
    rescue EncodingError
      string
    end
  end
end
