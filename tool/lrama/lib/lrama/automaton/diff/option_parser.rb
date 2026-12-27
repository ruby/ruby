# rbs_inline: enabled
# frozen_string_literal: true

require "optparse"

module Lrama
  module Automaton
    module Diff
      class OptionParser
        attr_reader :old_path, :new_path #: String
        attr_reader :defines, :old_defines, :new_defines #: Hash[String, String?]
        attr_reader :old_lr_type, :new_lr_type #: String?
        attr_reader :stages #: Array[Symbol]
        attr_reader :context #: Integer
        attr_reader :similarity #: Float
        attr_reader :output #: String?
        attr_reader :format #: String
        attr_reader :lookaheads, :exit_code #: bool
        attr_reader :color #: bool?

        # @rbs (Array[String] argv) -> void
        def initialize(argv)
          @defines = {}
          @old_defines = {}
          @new_defines = {}
          @stages = Matcher::STAGES
          @context = 1
          @similarity = 0.5
          @lookaheads = true
          @exit_code = false
          @format = "text"

          parser = ::OptionParser.new do |o|
            o.banner = "Usage: lrama diff [options] OLD NEW"
            o.separator "Compare two grammars or automaton snapshots."
            o.separator ""
            o.separator "Input:"
            o.on("-D", "--define=NAME[=VALUE]", "set a define on both inputs") { |v| add_define(@defines, v) }
            o.on("--old-define=NAME[=VALUE]", "set a define on OLD") { |v| add_define(@old_defines, v) }
            o.on("--new-define=NAME[=VALUE]", "set a define on NEW") { |v| add_define(@new_defines, v) }
            o.on("--old-lr-type=TYPE", %w[lalr ielr], "force OLD to use lalr or ielr") { |v| @old_lr_type = v }
            o.on("--new-lr-type=TYPE", %w[lalr ielr], "force NEW to use lalr or ielr") { |v| @new_lr_type = v }
            o.separator "Matching:"
            o.on("--match=LIST", "use matching stages from kernel,isocore,path,similar") do |v|
              stages = v.split(",", -1).map(&:to_sym)
              raise ::OptionParser::InvalidArgument, v if stages.empty? || !(stages - Matcher::STAGES).empty?
              @stages = stages
            end
            o.on("--similarity=RATIO", Float, "minimum kernel similarity (default 0.5)") do |v|
              raise ::OptionParser::InvalidArgument, v.to_s unless v.between?(0, 1)
              @similarity = v
            end
            o.separator "Output:"
            o.on("-f", "--format=FORMAT", %w[text json dot], "report format (text, json or dot)") { |v| @format = v }
            o.on("-o", "--output=FILE", "write report to FILE") { |v| @output = v }
            o.on("--[no-]lookaheads", "include reduction lookahead changes") { |v| @lookaheads = v }
            o.on("--context=N", Integer, "show DOT neighbors within N steps (default 1, -1 for all)") do |v|
              raise ::OptionParser::InvalidArgument, v.to_s if v < -1
              @context = v
            end
            o.on("--[no-]color", "color text output (default on a terminal)") { |v| @color = v }
            o.on("--exit-code", "exit with status 1 when changes are found") { @exit_code = true }
            o.on("-h", "--help", "show this help") { puts o; exit 0 }
          end
          paths = parser.parse(argv)
          raise ::OptionParser::InvalidArgument, parser.banner unless paths.size == 2
          @old_path, @new_path = paths.fetch(0), paths.fetch(1)
        end

        private

        # @rbs (Hash[String, String?] defines, String argument) -> void
        def add_define(defines, argument)
          key, value = argument.split("=", 2)
          raise ::OptionParser::InvalidArgument, argument if !key || key.empty?
          defines[key] = value
        end
      end
    end
  end
end
