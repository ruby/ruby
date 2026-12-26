#!/usr/bin/env ruby
# typed: ignore

require "erb"
require "fileutils"
require "yaml"

module Ruby::Prism
  module Template # :nodoc: all
    # The environment variables that change the generated files. The Rakefile
    # records their values in a stamp file that every generated file depends
    # on, so any variable read by a template must be listed here.
    ENVIRONMENT = %w[
      CHECK_FIELD_KIND
      PRISM_JAVA_BACKEND
      PRISM_SERIALIZE_ONLY_SEMANTICS_FIELDS
    ].to_h { |name| [name, ENV[name]] }.freeze

    SERIALIZE_ONLY_SEMANTICS_FIELDS = ENVIRONMENT["PRISM_SERIALIZE_ONLY_SEMANTICS_FIELDS"] || false
    CHECK_FIELD_KIND = ENVIRONMENT["CHECK_FIELD_KIND"] || false

    JAVA_BACKEND = ENVIRONMENT["PRISM_JAVA_BACKEND"] || "default"
    JAVA_IDENTIFIER_TYPE = JAVA_BACKEND == "truffleruby" ? "String" : "byte[]"
    INCLUDE_NODE_ID = !SERIALIZE_ONLY_SEMANTICS_FIELDS || JAVA_BACKEND == "jruby"

    COMMON_FLAGS_COUNT = 2

    # The byte that precedes the child subtrees of a node with a lazy field in
    # the serialized output (see NodeType#lazy_field). Node types are serialized
    # as 1 through the number of node types and 0 marks an absent optional node,
    # so this must be greater than the number of node types.
    LAZY_MARKER = 0xFF

    # Emit the exact bytes even on compilers with a different execution
    # character set for non-ASCII text.
    def self.c_string(string)
      escaped = string.b.gsub(/["\\?\x00-\x1f\x7f-\xff]/n) do |char|
        char.ord.between?(32, 126) ? "\\#{char}" : "\\%03o" % char.ord
      end
      %("#{escaped}")
    end

    # A diagnostic message alternates literal text with positional arguments.
    class Diagnostic
      FORMATS = { "slice" => "slice", "byte" => "byte", "hex" => "byte", "hex2" => "byte", "line" => "line" }.freeze

      attr_reader :name, :id, :level, :literals, :formats, :signature

      def initialize(config, warning: false)
        @name = config.fetch("name")
        @id = "PM_#{warning ? "WARN" : "ERR"}_#{name}"
        @level = "PM_#{warning ? "WARNING" : "ERROR"}_LEVEL_#{config.fetch("level", warning ? "default" : "syntax").upcase}"
        parts = config.fetch("message").split(/\{([a-z_][a-z_0-9]*)\}/, -1)
        @literals = []
        @formats = []
        parts.each_slice(2) do |literal, format|
          @literals << literal
          @formats << format if format
        end
        @signature = formats.map { |format| FORMATS.fetch(format) }
      end

      def byte_formats
        formats.select { |format| FORMATS.fetch(format) == "byte" }
      end
    end

    class DiagnosticSignature
      TYPES = { "slice" => "pm_string_t", "byte" => "uint8_t", "line" => "int32_t" }.freeze

      attr_reader :types

      def initialize(types)
        @types = types
      end

      def name
        types.join("_")
      end

      def parameters
        types.each_with_index.map { |type, index| "#{TYPES.fetch(type)} arg#{index}" }.join(", ")
      end
    end

    # This module contains methods for escaping characters in JavaDoc comments.
    module JavaDoc
      ESCAPES = {
        "'" => "&#39;",
        "\"" => "&quot;",
        "@" => "&#64;",
        "&" => "&amp;",
        "<" => "&lt;",
        ">" => "&gt;"
      }.freeze

      def self.escape(value)
        value.gsub(/['&"<>@]/, ESCAPES)
      end
    end

    # This module contains methods for escaping characters in Doxygen comments.
    module Doxygen
      # Similar to /verbatim ... /endverbatim but doesn't wrap the result in a code block.
      def self.verbatim(value)
        value.gsub(/[*%!`#<>_+@-]/, '\\\\\0')
      end
    end

    # A comment attached to a field or node.
    class ConfigComment
      attr_reader :value

      def initialize(value)
        @value = value
      end

      def each_line(&block)
        value.each_line { |line| yield line.prepend(" ").rstrip }
      end

      def each_rdoc_line(&block)
        code_block = false
        code = +""
        value.each_line do |line|
          # Wrap code in explicit language fences so there is syntax highlighting
          if line.start_with?("    ") && !code_block
            code_block = true
            yield " ```rb"
          elsif !line.strip.empty? && !line.start_with?("    ") && code_block
            code_block = false
            rdoc_close_codeblock(code, &block)
            code = +""
          end

          if code_block
            line = line.delete_prefix("    ")
            code << line
          end
          yield line.prepend(" ").rstrip
        end

        # Close trailing blocks
        rdoc_close_codeblock(code, &block) if code_block
      end

      def rdoc_close_codeblock(code, &block)
        yield " ```"
        return if code.strip.empty?

        code.gsub!(/^[\s^]*$/, "") # clear marker lines
        encoded = [code].pack("m0").tr("+/", "-_").delete("=") # base64 urlsafe
        yield ""
        yield " [Explore code sample](https://ruby.github.io/prism/playground.html##{encoded})"
      end

      def each_java_line(&block)
        ConfigComment.new(JavaDoc.escape(value)).each_line(&block)
      end
    end

    # This represents a field on a node. It contains all of the necessary
    # information to template out the code for that field.
    class Field
      attr_reader :name, :comment, :options

      def initialize(name:, comment: nil, **options)
        @name = name
        @comment = comment
        @options = options
      end

      def each_comment_line(&block)
        ConfigComment.new(comment).each_line(&block) if comment
      end

      def each_comment_rdoc_line(&block)
        ConfigComment.new(comment).each_rdoc_line(&block) if comment
      end

      def each_comment_java_line(&block)
        ConfigComment.new(comment).each_java_line(&block) if comment
      end

      def semantic_field?
        true
      end

      def should_be_serialized?
        SERIALIZE_ONLY_SEMANTICS_FIELDS ? semantic_field? : true
      end

      # The type the node's initializer takes for this field.
      def rbs_param_class
        rbs_class
      end
    end

    # Some node fields can be specialized if they point to a specific kind of
    # node and not just a generic node.
    class NodeKindField < Field
      # The C type to use for this field as a function parameter.
      def c_param
        "struct #{c_type} *#{name}"
      end

      def initialize(kind:, **options)
        @kind = kind
        super(**options)
      end

      def c_type
        if specific_kind
          "pm_#{specific_kind.gsub(/(?<=.)[A-Z]/, "_\\0").downcase}"
        else
          "pm_node"
        end
      end

      def ruby_type
        specific_kind || "Node"
      end

      def java_type
        specific_kind || "Node"
      end

      def java_cast
        if specific_kind
          "(Nodes.#{@kind}) "
        else
          ""
        end
      end

      def specific_kind
        @kind unless @kind.is_a?(Array)
      end

      def union_kind
        @kind if @kind.is_a?(Array)
      end
    end

    # This represents a field on a node that is itself a node. We pass them as
    # references and store them as references.
    class NodeField < NodeKindField
      def rbs_class
        if specific_kind
          specific_kind
        elsif union_kind
          "(#{union_kind.join(" | ")})"
        else
          "Ruby::Prism::node"
        end
      end

      def call_seq_type
        if specific_kind
          specific_kind
        elsif union_kind
          union_kind.join(" | ")
        else
          "Node"
        end
      end

      def check_field_kind
        if union_kind
          "[#{union_kind.join(', ')}, ErrorRecoveryNode].include?(#{name}.class)"
        else
          "#{name}.is_a?(#{ruby_type}) || #{name}.is_a?(ErrorRecoveryNode)"
        end
      end
    end

    # This represents a field on a node that is itself a node and can be
    # optionally null. We pass them as references and store them as references.
    class OptionalNodeField < NodeKindField
      def rbs_class
        if specific_kind
          "#{specific_kind}?"
        elsif union_kind
          "(#{union_kind.join(" | ")})?"
        else
          "Ruby::Prism::node?"
        end
      end

      def call_seq_type
        if specific_kind
          "#{specific_kind} | nil"
        elsif union_kind
          [*union_kind, "nil"].join(" | ")
        else
          "Node | nil"
        end
      end

      def check_field_kind
        if union_kind
          "[#{union_kind.join(', ')}, ErrorRecoveryNode, NilClass].include?(#{name}.class)"
        else
          "#{name}.nil? || #{name}.is_a?(#{ruby_type}) || #{name}.is_a?(ErrorRecoveryNode)"
        end
      end
    end

    # This represents a field on a node that is a list of nodes. We pass them as
    # references and store them directly on the struct.
    class NodeListField < NodeKindField
      def c_param
        "pm_node_list_t #{name}"
      end

      def element_rbs_class
        if specific_kind
          "#{specific_kind}"
        elsif union_kind
          "#{union_kind.join(" | ")}"
        else
          "Ruby::Prism::node"
        end
      end

      def rbs_class
        "Array[#{element_rbs_class}]"
      end

      def call_seq_type
        if specific_kind
          "Array[#{specific_kind}]"
        elsif union_kind
          "Array[#{union_kind.join(" | ")}]"
        else
          "Array[Node]"
        end
      end

      def java_type
        "#{super}[]"
      end

      def check_field_kind
        if union_kind
          "#{name}.all? { |n| [#{union_kind.join(', ')}, ErrorRecoveryNode].include?(n.class) }"
        else
          "#{name}.all? { |n| n.is_a?(#{ruby_type}) || n.is_a?(ErrorRecoveryNode) }"
        end
      end
    end

    # This represents a field on a node that is the ID of a string interned
    # through the parser's constant pool.
    class ConstantField < Field
      def c_param
        "pm_constant_id_t #{name}"
      end

      def rbs_class
        "Symbol"
      end

      def call_seq_type
        "Symbol"
      end

      def java_type
        JAVA_IDENTIFIER_TYPE
      end
    end

    # This represents a field on a node that is the ID of a string interned
    # through the parser's constant pool and can be optionally null.
    class OptionalConstantField < Field
      def c_param
        "pm_constant_id_t #{name}"
      end

      def rbs_class
        "Symbol?"
      end

      def call_seq_type
        "Symbol | nil"
      end

      def java_type
        JAVA_IDENTIFIER_TYPE
      end
    end

    # This represents a field on a node that is a list of IDs that are associated
    # with strings interned through the parser's constant pool.
    class ConstantListField < Field
      def c_param
        "pm_constant_id_list_t #{name}"
      end

      def rbs_class
        "Array[Symbol]"
      end

      def call_seq_type
        "Array[Symbol]"
      end

      def java_type
        "#{JAVA_IDENTIFIER_TYPE}[]"
      end
    end

    # This represents a field on a node that is a string.
    class StringField < Field
      def c_param
        "pm_string_t #{name}"
      end

      def rbs_class
        "String"
      end

      def call_seq_type
        "String"
      end

      def java_type
        "byte[]"
      end
    end

    # This represents a string field that uses the filepath encoding.
    class FilepathField < StringField
    end

    # This represents a field on a node that is a location.
    class LocationField < Field
      def c_param
        "pm_location_t #{name}"
      end

      def semantic_field?
        false
      end

      def rbs_class
        "Location"
      end

      # Until it is read, the node holds the location packed into an integer.
      def rbs_param_class
        "Location | Integer"
      end

      def call_seq_type
        "Location"
      end

      def java_type
        "Location"
      end
    end

    # This represents a field on a node that is a location that is optional.
    class OptionalLocationField < Field
      def c_param
        "pm_location_t #{name}"
      end

      def semantic_field?
        false
      end

      def rbs_class
        "Location?"
      end

      def rbs_param_class
        "(Location | Integer)?"
      end

      def call_seq_type
        "Location | nil"
      end

      def java_type
        "Location"
      end
    end

    # This represents an integer field.
    class UInt8Field < Field
      def c_param
        "uint8_t #{name}"
      end

      def rbs_class
        "Integer"
      end

      def call_seq_type
        "Integer"
      end

      def java_type
        "int"
      end
    end

    # This represents an integer field.
    class UInt32Field < Field
      def c_param
        "uint32_t #{name}"
      end

      def rbs_class
        "Integer"
      end

      def call_seq_type
        "Integer"
      end

      def java_type
        "int"
      end
    end

    # This represents an arbitrarily-sized integer. When it gets to Ruby it will
    # be an Integer.
    class IntegerField < Field
      def c_param
        "pm_integer_t #{name}"
      end

      def rbs_class
        "Integer"
      end

      def call_seq_type
        "Integer"
      end

      def java_type
        "Object"
      end
    end

    # This represents a double-precision floating point number. When it gets to
    # Ruby it will be a Float.
    class DoubleField < Field
      def c_param
        "double #{name}"
      end

      def rbs_class
        "Float"
      end

      def call_seq_type
        "Float"
      end

      def java_type
        "double"
      end
    end

    # This class represents a node in the tree, configured by the config.yml file
    # in YAML format. It contains information about the name of the node and the
    # various child nodes it contains.
    class NodeType
      attr_reader :name, :type, :human, :flags, :fields, :newline, :comment

      def initialize(config, flags)
        @name = config.fetch("name")

        type = @name.gsub(/(?<=.)[A-Z]/, "_\\0")
        @type = "PM_#{type.upcase}"
        @human = type.downcase

        @fields =
          config.fetch("fields", []).map do |field|
            type = field_type_for(field.fetch("type"))

            options = field.transform_keys(&:to_sym)
            options.delete(:type)

            # If/when we have documentation on every field, this should be
            # changed to use fetch instead of delete.
            comment = options.delete(:comment)

            if kinds = options[:kind]
              kinds = [kinds] unless kinds.is_a?(Array)
              kinds = kinds.map do |kind|
                case kind
                when "non-void expression"
                  # the actual list of types would be way too long
                  "Node"
                when "pattern expression"
                  # the list of all possible types is too long with 37+ different classes
                  "Node"
                else
                  kind
                end
              end.compact
              if kinds.size == 1
                kinds = kinds.first
                kinds = nil if kinds == "Node"
              end
              options[:kind] = kinds
            else
              if type < NodeKindField
                raise "Missing kind in config.yml for field #{@name}##{options.fetch(:name)}"
              end
            end

            type.new(comment: comment, **options)
          end

        @flags = config.key?("flags") ? flags.fetch(config.fetch("flags")) : nil
        @newline = config.fetch("newline", true)
        @comment = config.fetch("comment")
      end

      def each_comment_line(&block)
        ConfigComment.new(comment).each_line(&block)
      end

      def each_comment_rdoc_line(&block)
        ConfigComment.new(comment).each_rdoc_line(&block)
      end

      def each_comment_java_line(&block)
        ConfigComment.new(comment).each_java_line(&block)
      end

      def semantic_fields
        @semantic_fields ||= @fields.select(&:semantic_field?)
      end

      # The fields that hold child nodes. In the serialized output, their
      # subtrees are written in field order ahead of this node's own record.
      def child_fields
        @child_fields ||= fields.grep(NodeKindField)
      end

      # The field whose subtree loaders can skip and deserialize on demand. In
      # the serialized output, the node's child subtrees are preceded by
      # LAZY_MARKER and two uint32 values: the byte length of the subtrees
      # before this field's subtree, and the byte length of this field's
      # subtree.
      def lazy_field
        fields.find { |field| field.name == "body" } if name == "DefNode"
      end

      private

      def field_type_for(name)
        case name
        when "node"       then NodeField
        when "node?"      then OptionalNodeField
        when "node[]"     then NodeListField
        when "string"     then StringField
        when "filepath"   then FilepathField
        when "constant"   then ConstantField
        when "constant?"  then OptionalConstantField
        when "constant[]" then ConstantListField
        when "location"   then LocationField
        when "location?"  then OptionalLocationField
        when "uint8"      then UInt8Field
        when "uint32"     then UInt32Field
        when "integer"    then IntegerField
        when "double"     then DoubleField
        else raise("Unknown field type: #{name.inspect}")
        end
      end
    end

    # This represents a token in the lexer.
    class Token
      attr_reader :name, :value, :comment, :diagnostic_name

      def initialize(config)
        @name = config.fetch("name")
        @value = config["value"]
        @comment = config.fetch("comment")
        @diagnostic_name = config.fetch("diagnostic_name")
      end
    end

    # Represents a set of flags that should be internally represented with an enum.
    class Flags
      # Represents an individual flag within a set of flags.
      class Flag
        attr_reader :name, :camelcase, :comment

        def initialize(config)
          @name = config.fetch("name")
          @camelcase = @name.split("_").map(&:capitalize).join
          @comment = config.fetch("comment")
        end
      end

      attr_reader :name, :human, :values, :comment

      def initialize(config)
        @name = config.fetch("name")
        @human = @name.gsub(/(?<=.)[A-Z]/, "_\\0").downcase
        @values = config.fetch("values").map { |flag| Flag.new(flag) }
        @comment = config.fetch("comment")
      end

      def self.empty
        new("name" => "", "values" => [], "comment" => "")
      end
    end

    class << self
      # This templates out a file using ERB with the given locals. The locals are
      # derived from the config.yml file.
      def render(name, write_to: nil)
        filepath = "templates/#{name}.erb"
        template = File.expand_path("../#{filepath}", __dir__)

        erb = read_template(template)
        extension = File.extname(filepath.gsub(".erb", ""))

        heading =
          if extension == ".rb"
            <<~HEADING
            # frozen_string_literal: true
            # :markup: markdown

            =begin
            --
            This file is generated by the templates/template.rb script and should not be
            modified manually. See #{filepath}
            if you are looking to modify the template
            ++
            =end

            HEADING
          else
            <<~HEADING
            /*----------------------------------------------------------------------------*/
            /* This file is generated by the templates/template.rb script and should not  */
            /* be modified manually. See                                                  */
            /* #{filepath.ljust(74)} */
            /* if you are looking to modify the                                           */
            /* template                                                                   */
            /*----------------------------------------------------------------------------*/

            HEADING
          end

        write_to ||= File.expand_path("../#{name}", __dir__)
        contents = heading + erb.result_with_hash(locals)

        if (extension == ".c" || extension == ".h") && !contents.ascii_only?
          # Enforce that we only have ASCII characters here. This is necessary
          # for non-UTF-8 locales that only allow ASCII characters in C source
          # files.
          contents.each_line.with_index(1) do |line, line_number|
            raise "Non-ASCII character on line #{line_number} of #{write_to}" unless line.ascii_only?
          end
        end

        begin
          FileUtils.mkdir_p(File.dirname(write_to))
          File.write(write_to, contents)
        rescue SystemCallError # EACCES, EPERM, EROFS, etc.
          # Fall back to the current directory
          FileUtils.mkdir_p(File.dirname(name))
          File.write(name, contents)
        end
      end

      private

      def read_template(filepath)
        template = File.read(filepath, encoding: Encoding::UTF_8)
        erb = erb(template)
        erb.filename = filepath
        erb
      end

      def erb(template)
        ERB.new(template, trim_mode: "-")
      end

      def locals
        @locals ||=
          begin
            config = YAML.load_file(File.expand_path("../config.yml", __dir__))
            flags = config.fetch("flags").to_h { |flags| [flags["name"], Flags.new(flags)] }

            nodes = config.fetch("nodes").map { |node| NodeType.new(node, flags) }.sort_by(&:name)
            raise "Too many node types to reserve LAZY_MARKER" if nodes.length >= LAZY_MARKER

            nodes.each do |node|
              if (field = node.lazy_field) && !field.is_a?(OptionalNodeField)
                raise "Lazy field #{node.name}##{field.name} must be an optional node field"
              end
            end

            errors = config.fetch("errors").map { |error| Diagnostic.new(error) }
            warnings = config.fetch("warnings").map { |warning| Diagnostic.new(warning, warning: true) }
            diagnostics = errors + warnings

            {
              errors: errors,
              warnings: warnings,
              diagnostics: diagnostics,
              diagnostic_signatures: diagnostics.map(&:signature).reject(&:empty?).uniq.sort.map { |types| DiagnosticSignature.new(types) },
              nodes: nodes,
              tokens: config.fetch("tokens").map { |token| Token.new(token) },
              flags: flags.values
            }
          end
      end
    end

    TEMPLATES = [
      "ext/prism/api_node.c",
      "include/prism/ast.h",
      "include/prism/ast.hpp",
      "include/prism/internal/diagnostic.h",
      "javascript/src/deserialize.js",
      "javascript/src/nodes.js",
      "javascript/src/visitor.js",
      "java/api/src/main/java-templates/org/ruby_lang/prism/Loader.java",
      "java/api/src/main/java-templates/org/ruby_lang/prism/Nodes.java",
      "java/api/src/main/java-templates/org/ruby_lang/prism/AbstractNodeVisitor.java",
      "lib/prism/compiler.rb",
      "lib/prism/dispatcher.rb",
      "lib/prism/dot_visitor.rb",
      "lib/prism/dsl.rb",
      "lib/prism/inspect_visitor.rb",
      "lib/prism/mutation_compiler.rb",
      "lib/prism/node.rb",
      "lib/prism/reflection.rb",
      "lib/prism/serialize.rb",
      "lib/prism/visitor.rb",
      "src/diagnostic.c",
      "src/json.c",
      "src/node.c",
      "src/prettyprint.c",
      "src/serialize.c",
      "src/tokens.c"
    ]
  end
end

if __FILE__ == $0
  if ARGV.empty?
    Ruby::Prism::Template::TEMPLATES.each { |filepath| Ruby::Prism::Template.render(filepath) }
  else # ruby/ruby
    name, write_to = ARGV
    Ruby::Prism::Template.render(name, write_to: write_to)
  end
end
