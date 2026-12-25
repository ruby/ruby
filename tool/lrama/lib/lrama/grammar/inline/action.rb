# rbs_inline: enabled
# frozen_string_literal: true

require "set"
require_relative "action/expanded_action"
require_relative "action/generated_code"
require_relative "action/stack_action"

module Lrama
  class Grammar
    class Inline
      class Action
        # @rbs!
        #   type prefix = [Integer, Lexer::Token::UserCode, String?, Lexer::Token::UserCode?]

        # @rbs (RuleBuilder source, Parameterized::Rule rule, Parameterized::Rhs rhs, Integer index, Lexer::Token::Tag? tag) -> void
        def initialize(source, rule, rhs, index, tag)
          @source = source
          @rhs = rhs
          @index = index
          @size = rhs.symbols.length
          @tag = tag
          @rule = rule
          @value = "yyinline_#{source.parameterized_resolver.inline_counter.increment}"
          @location = "#{@value}_loc"
          prepare_inline_action(rhs.action)
        end

        # @rbs () -> Node::RuleRhs::Action?
        def stack_action
          return unless @on_stack

          location = @source.rhs.fetch(@index).location
          @source.parameterized_resolver.inline_midrules[location] = @rule.name
          outer = @source.action
          prefixes = outer.is_a?(ExpandedAction) ? outer.prefixes : [] #: Array[prefix]
          previous = previous_location(prefixes)
          code = action_prefix(previous, location_dependencies(prefixes, previous))
          origin = Node::RuleRhs::Action.new(code: Lexer::Token::UserCode.new(s_value: code, location: location), tag: @tag, location: location)
          StackAction.new([], code, origin, nil, nil)
        end

        # @rbs (Node::RuleRhs::Action action, Integer position) -> Node::RuleRhs::Action
        def rewrite_midrule(action, position)
          code = @source.positional_action_code(action.code, position: position)
          before, after = split_prefixes(action)
          body = outer_body(action, position: position)
          default_location = action.default_location if action.is_a?(ExpandedAction)
          default_location = rewrite_outer(default_location) if default_location
          if midrule_needs_location_prefix?(code, position)
            location = action.code.location
            before << midrule_location_prefix(before, location)
            default_location ||= midrule_default_location(position, location)
          end
          action_type = action.is_a?(StackAction) ? StackAction : ExpandedAction
          action_type.new(before.concat(after), body, action, nil, default_location)
        end

        # @rbs () -> Node::RuleRhs::Action?
        def expand
          outer = @source.action
          origin = outer || @rhs.action || implicit_action_origin
          return unless origin

          before, after = split_prefixes(outer)
          body = outer_body(outer)
          location = origin.code.location
          initial_value = expanded_initial_value(outer, location)
          default_location = expanded_default_location(outer, location)
          prefix = expanded_prefix(before, location)
          before << prefix if prefix
          before.concat(after)
          return unless outer || !before.empty? || initial_value || default_location

          ExpandedAction.new(before, body, origin, initial_value, default_location)
        end

        private

        # @rbs (Node::RuleRhs::Action? inner) -> void
        def prepare_inline_action(inner)
          code = @source.positional_action_code(inner.code, symbols: @rhs.symbols, lhs_name: @rule.name, lhs_alias: nil) if inner
          refs = code&.references.to_a
          @binds_value = refs.any? { |ref| ref.type == :dollar && ref.name == "$" }
          custom_location = refs.any? { |ref| ref.type == :at && ref.name == "$" }
          @empty_action = !!inner && inner.code.empty?
          @logical_locations = custom_location || @source.parameterized_resolver.locations
          @uses_location = @logical_locations
          find_location_successors
          @on_stack = needs_saved_result?(custom_location)
          @inline_code = inner_code(code) if code
        end

        # @rbs () -> void
        def find_location_successors
          @location_end = @index
          @value_successors = Set.new #: Set[Integer]
          while @logical_locations
            following = @source.rhs[@location_end + 1]
            break unless following.is_a?(Node::RuleRhs::Symbol) || following.is_a?(Node::RuleRhs::InstantiateRule)
            following_rule = @source.parameterized_resolver.find_inline(following)
            break unless following_rule

            @location_end += 1
            @value_successors.add(@location_end + 1) if may_bind_value?(following_rule)
          end
        end

        # @rbs (Lexer::Token::UserCode code, Integer position) -> bool
        def midrule_needs_location_prefix?(code, position)
          !@on_stack && (@size != 1 || @uses_location) && midrule_needs_location?(code, position)
        end

        # @rbs (Array[prefix] before, Lexer::Location location) -> prefix
        def midrule_location_prefix(before, location)
          text = location_prefix(previous_location(before))
          code = Lexer::Token::UserCode.new(s_value: text, location: location)
          [@index + @size, code, @location, code]
        end

        # @rbs (Integer position, Lexer::Location location) -> Lexer::Token::UserCode?
        def midrule_default_location(position, location)
          return unless @logical_locations && position == @index + 2

          text = " { YYLTYPE rhs[] = { #{@location} }; YYLLOC_DEFAULT(@$, rhs, 0); } "
          Lexer::Token::UserCode.new(s_value: text, location: location)
        end

        # @rbs () -> Node::RuleRhs::Action?
        def implicit_action_origin
          return unless @logical_locations

          location = @source.rhs.fetch(@index).location
          code = Lexer::Token::UserCode.new(s_value: "", location: location)
          Node::RuleRhs::Action.new(code: code, location: location)
        end

        # @rbs (Node::RuleRhs::Action? outer, Lexer::Location location) -> String?
        def expanded_initial_value(outer, location)
          initial_value = outer.initial_value if outer.is_a?(ExpandedAction)
          if initial_value
            code = GeneratedCode.new(s_value: initial_value, location: location)
            rewrite_outer(code).s_value
          elsif @index == 0 && @binds_value
            @on_stack ? stack_value(@size + 1) : @value
          end
        end

        # @rbs (Node::RuleRhs::Action? outer, Lexer::Location location) -> Lexer::Token::UserCode?
        def expanded_default_location(outer, location)
          code = outer.default_location if outer.is_a?(ExpandedAction)
          if !code && @logical_locations
            text = location_default("@$", 0, @source.rhs.length)
            code = Lexer::Token::UserCode.new(s_value: text, location: location)
          end
          rewrite_outer(code) if code
        end

        # @rbs (Array[prefix] before, Lexer::Location location) -> prefix?
        def expanded_prefix(before, location)
          return if @on_stack

          previous = previous_location(before)
          text = action_prefix(previous)
          return if text.empty?

          code = Lexer::Token::UserCode.new(s_value: text, location: location)
          name = @location if @uses_location
          location_code = Lexer::Token::UserCode.new(s_value: location_prefix(previous), location: location) if name
          [@index + @size, code, name, location_code]
        end

        # @rbs (Node::RuleRhs::Action? action) -> [Array[prefix], Array[prefix]]
        def split_prefixes(action)
          prefixes = action.is_a?(ExpandedAction) ? action.prefixes : [] #: Array[prefix]
          # Previous siblings run before this action, and enclosing actions run after it.
          before, after = prefixes.partition { |last, _code| last <= @index }
          rewritten = after.map do |last, code, name, location|
            [last + offset, rewrite_outer(code), name, location && rewrite_outer(location)] #: prefix
          end
          [before, rewritten]
        end

        # @rbs (Array[prefix] prefixes) -> String?
        def previous_location(prefixes)
          prefixes.reverse_each do |last, _code, name|
            return name if last == @index && name
          end
          nil
        end

        # @rbs (Array[prefix] prefixes, String? previous) -> String
        def location_dependencies(prefixes, previous)
          return "" unless previous

          # Only location calculations may be replayed in a generated reduction.
          needed = Set.new([previous])
          definitions = [] #: Array[String]
          prefixes.reverse_each do |_last, _code, name, location|
            next unless name && location && needed.include?(name)

            text = location.s_value
            definitions << text
            dependencies = text.scan(/\byyinline_\d+_loc\b/) #: Array[String]
            needed.merge(dependencies)
          end
          definitions.reverse.join
        end

        # @rbs (bool custom_location) -> bool
        def needs_saved_result?(custom_location)
          return false unless @binds_value || custom_location

          @source.rhs.each_with_index.any? do |node, index|
            next false unless index > @index && node.is_a?(Node::RuleRhs::Action)

            code = @source.positional_action_code(node.code, position: index + 1)
            (custom_location && midrule_needs_location?(code, index + 1)) ||
              (@binds_value && code.references.any? { |ref| ref.type != :at && ref.index == @index + 1 })
          end
        end

        # @rbs (Parameterized::Rule rule) -> bool
        def may_bind_value?(rule)
          return true unless rule.parameters.empty?

          rule.rhs.any? do |alternative|
            alternative.action || alternative.symbols.any? { |symbol| @source.parameterized_resolver.find_inline(symbol) }
          end
        end

        # @rbs (Lexer::Token::UserCode code, Integer position) -> bool
        def midrule_needs_location?(code, position)
          return true if position == @location_end + 2

          code.references.any? do |ref|
            if ref.type == :at
              (@index + 1..@location_end + 1).cover?(ref.index)
            else
              # Saving a successor's value also requires the location it reduces from.
              @value_successors.include?(ref.index)
            end
          end
        end

        # @rbs (Lexer::Token::UserCode code) -> String
        def inner_code(code)
          replace_references(code) do |ref|
            if ref.name == "$" && ref.type == :dollar
              value(ref)
            elsif ref.name == "$" && ref.type == :at
              location_target
            elsif ref.index
              ref.spelling(ref.index + @index)
            end
          end
        end

        # @rbs (String? previous, ?String location_setup) -> String
        def action_prefix(previous, location_setup = "")
          prefix = +""
          if @uses_location
            prefix << if @on_stack
              location_default("@$", @index, @size, previous: previous, setup: location_setup)
            else
              location_prefix(previous)
            end
          end
          if @binds_value
            if @size > 0
              target = @on_stack ? "yyval" : "YYSTYPE #{@value}"
              prefix << " #{target} = #{stack_value(@index + 1)};"
            elsif !@on_stack
              prefix << " YYSTYPE #{@value};"
            end
          end
          prefix << " { #{@inline_code} } " if @inline_code
          prefix
        end

        # @rbs (Node::RuleRhs::Action? outer, ?position: Integer) -> String
        def outer_body(outer, position: @source.rhs.length + 1)
          if outer
            code =
              if outer.is_a?(ExpandedAction)
                Lexer::Token::UserCode.new(s_value: outer.body, location: outer.code.location)
              else
                @source.positional_action_code(outer.code, position: position)
              end
            rewrite_outer(code).s_value
          else
            ""
          end
        end

        # @rbs () -> Integer
        def offset
          @on_stack ? @size : @size - 1
        end

        # @rbs (Lexer::Token::UserCode code) -> Lexer::Token::UserCode
        def rewrite_outer(code)
          if code.s_value.include?("(yyvsp[1 + $:")
            code = GeneratedCode.new(s_value: code.s_value, location: code.location)
          end
          text = replace_references(code) do |ref|
            next unless ref.index && ref.index > @index
            next rewrite_inline_reference(code, ref) if ref.index == @index + 1

            ref.type == :stack_value ? stack_value(ref.index + offset) : ref.spelling(ref.index + offset)
          end
          Lexer::Token::UserCode.new(s_value: text, location: code.location)
        end

        # @rbs (Lexer::Token::UserCode code, Reference ref) -> String?
        def rewrite_inline_reference(code, ref)
          case ref.type
          when :stack_value
            return stack_value(ref.index) unless @binds_value

            return @on_stack ? stack_value(ref.index + offset) : "(#{@value})"
          when :dollar
            return rewrite_inline_value(code, ref)
          when :at
            if @size != 1 || @uses_location
              @uses_location = true
              return @on_stack ? ref.spelling(ref.index + offset) : @location
            end
          end
          ref.spelling(ref.index + offset)
        end

        # @rbs (Lexer::Token::UserCode code, Reference ref) -> String?
        def rewrite_inline_value(code, ref)
          return @on_stack ? ref.spelling(ref.index + offset) : value(ref) if @binds_value

          if @tag && @size.zero? && @empty_action
            code.invalid_ref(ref, "Empty inline rule '#{@rule.name}' must assign to $$ before its value can be read.")
          end
          ref.spelling(ref.index, ref.ex_tag || @tag)
        end

        # @rbs (Lexer::Token::UserCode code) { (Reference) -> String? } -> String
        def replace_references(code)
          text = code.s_value.dup
          code.references.reverse_each do |ref|
            replacement = yield ref
            text[ref.first_column...ref.last_column] = replacement if replacement
          end
          text
        end

        # @rbs (Integer position) -> String
        def stack_value(position)
          "(yyvsp[1 + $:#{position}])"
        end

        # @rbs (String target, Integer index, Integer size, ?previous: String?, ?setup: String) -> String
        def location_default(target, index, size, previous: nil, setup: "")
          positions = [previous || "@#{index}"] + ((index + 1)..(index + size)).map { |i| "@#{i}" }
          " { #{setup}YYLTYPE rhs[] = { #{positions.join(', ')} }; YYLLOC_DEFAULT(#{target}, rhs, #{size}); } "
        end

        # @rbs (String? previous) -> String
        def location_prefix(previous)
          " YYLTYPE #{@location};" + location_default(@location, @index, @size, previous: previous)
        end

        # @rbs () -> String
        def location_target
          @on_stack ? "@$" : @location
        end

        # @rbs (Reference ref) -> String
        def value(ref)
          tag = ref.ex_tag || @tag
          target = @on_stack ? "yyval" : @value
          return "#{target}.#{tag.member}" if tag.is_a?(Lexer::Token::Tag)
          if @source.parameterized_resolver.union_defined
            raise "Tag is not specified for inline rule '#{@rule.name}'"
          end
          target
        end
      end
    end
  end
end
