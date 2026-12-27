# rbs_inline: enabled
# frozen_string_literal: true

require "json"

module Lrama
  module Automaton
    module Snapshot
      FORMAT = "lrama-graph"
      VERSION = 1

      # @rbs (Graph graph) -> String
      def self.dump(graph)
        JSON.pretty_generate({format: FORMAT, format_version: VERSION}.merge(to_h(graph)))
      end

      # @rbs (Struct[untyped] record) -> Hash[Symbol, untyped]
      def self.to_h(record)
        record.to_h.transform_values do |value|
          case value
          when Struct
            to_h(value)
          when Array
            value.map { |item| item.is_a?(Struct) ? to_h(item) : item }
          else
            value
          end
        end
      end

      # @rbs (String text) -> Graph
      def self.load(text)
        root = JSON.parse(text)
        raise ArgumentError, "expected snapshot format #{FORMAT}" unless root.is_a?(Hash) && root["format"] == FORMAT
        version = root["format_version"]
        raise ArgumentError, "unsupported snapshot version #{version.inspect} (expected #{VERSION})" unless VERSION.eql?(version)

        meta = field(root, "meta", Hash)
        defines = field(meta, "defines", Hash)
        unless defines.values.all? { |v| v.nil? || v.is_a?(String) }
          raise ArgumentError, "invalid snapshot defines"
        end
        graph = Graph.new(
          meta: Meta.new(lrama_version: field(meta, "lrama_version", String), grammar_file: field(meta, "grammar_file", String),
                         lr_type: enum(meta, "lr_type", %w[lalr ielr]), defines: defines.sort.to_h),
          symbols: records(root, "symbols") do |s|
            SymbolInfo.new(name: field(s, "name", String), kind: enum(s, "kind", %w[term nterm]), display_name: field(s, "display_name", String))
          end,
          rules: strings(root, "rules"),
          states: records(root, "states") { |s| node(s) }
        )
        validate_states(graph.states)
        graph.sort!
      end

      # @rbs (Hash[String, untyped] data) -> Node
      def self.node(data)
        Node.new(
          id: field(data, "id", Integer),
          accessing_symbol: field(data, "accessing_symbol", String),
          kernel: strings(data, "kernel"),
          transitions: records(data, "transitions") do |t|
            Transition.new(symbol: field(t, "symbol", String), kind: enum(t, "kind", %w[shift goto]),
                           to: field(t, "to", Integer), selected: field(t, "selected", TrueClass, FalseClass))
          end,
          reductions: records(data, "reductions") do |r|
            Reduction.new(rule: field(r, "rule", String), lookahead: strings(r, "lookahead", nullable: true),
                          selected: strings(r, "selected", nullable: true))
          end,
          default_reduction: field(data, "default_reduction", String, NilClass),
          conflicts: records(data, "conflicts") do |c|
            type = enum(c, "type", %w[shift_reduce reduce_reduce])
            rules = strings(c, "rules")
            raise ArgumentError, "invalid rules for #{type} conflict" unless rules.size == (type == :shift_reduce ? 1 : 2)
            Conflict.new(type: type, symbols: strings(c, "symbols"), rules: rules)
          end,
          resolutions: records(data, "resolutions") do |r|
            Resolution.new(symbol: field(r, "symbol", String), rule: field(r, "rule", String),
                           which: enum(r, "which", %w[shift reduce error]), by_precedence: field(r, "by_precedence", TrueClass, FalseClass))
          end,
          split_from: field(data, "split_from", Integer, NilClass)
        )
      end

      # @rbs (Array[Node] states) -> void
      def self.validate_states(states)
        ids = states.map(&:id).to_set
        raise ArgumentError, "snapshot has no initial state 0" unless ids.include?(0)
        raise ArgumentError, "duplicate state ID in snapshot" if ids.size != states.size

        states.each do |state|
          raise ArgumentError, "invalid state ID #{state.id}" if state.id.negative?
          if state.transitions.uniq(&:symbol).size != state.transitions.size
            raise ArgumentError, "duplicate transition symbol in state #{state.id}"
          end
          if state.reductions.uniq(&:rule).size != state.reductions.size
            raise ArgumentError, "duplicate reduction rule in state #{state.id}"
          end
          targets = state.transitions.map(&:to)
          targets << state.split_from if state.split_from
          targets.each do |id|
            raise ArgumentError, "unknown state #{id} referenced by state #{state.id}" unless ids.include?(id)
          end
        end
      end

      # @rbs (Hash[String, untyped] data, String key, *Class types) -> untyped
      def self.field(data, key, *types)
        value = data.fetch(key) { raise ArgumentError, "missing snapshot field #{key}" }
        raise ArgumentError, "invalid snapshot field #{key}" unless types.any? { |type| value.is_a?(type) }
        value
      end

      # @rbs [T] (Hash[String, untyped] data, String key) { (Hash[String, untyped]) -> T } -> Array[T]
      def self.records(data, key)
        field(data, key, Array).map do |entry|
          raise ArgumentError, "expected an object in #{key}" unless entry.is_a?(Hash)
          yield entry
        end
      end

      # @rbs (Hash[String, untyped] data, String key) -> Array[String]
      #    | (Hash[String, untyped] data, String key, nullable: bool) -> Array[String]?
      def self.strings(data, key, nullable: false)
        return if nullable && data.fetch(key).nil?
        values = field(data, key, Array)
        raise ArgumentError, "expected strings in #{key}" unless values.all? { |v| v.is_a?(String) }
        values
      end

      # @rbs (Hash[String, untyped] data, String key, Array[String] allowed) -> Symbol
      def self.enum(data, key, allowed)
        value = field(data, key, String)
        raise ArgumentError, "invalid snapshot #{key}: #{value.inspect}" unless allowed.include?(value)
        value.to_sym
      end

      private_class_method :node, :validate_states, :field, :records, :strings, :enum
    end
  end
end
