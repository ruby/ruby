# for ast.c

# AbstractSyntaxTree provides methods to parse Ruby code into
# abstract syntax trees. The nodes in the tree
# are instances of RubyVM::AbstractSyntaxTree::Node.
#
# This module is MRI specific as it exposes implementation details
# of the MRI abstract syntax tree.
#
# This module is experimental and its API is not stable, therefore it might
# change without notice. As examples, the order of children nodes is not
# guaranteed, the number of children nodes might change, there is no way to
# access children nodes by name, etc.
#
# Prism is the official Ruby API to parse Ruby code. It has a stable API
# and is available on most Ruby implementations.
# Therefore, it is the recommended replacement.
# Using RubyVM::AbstractSyntaxTree is discouraged for new code for the reasons
# above and because AbstractSyntaxTree might become deprecated in the future.
#
module RubyVM::AbstractSyntaxTree

  #  call-seq:
  #     RubyVM::AbstractSyntaxTree.parse(string, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false) -> RubyVM::AbstractSyntaxTree::Node
  #
  #  Parses the given _string_ with parse.y and returns the root node of
  #  the resulting abstract syntax tree. This works regardless of which
  #  parser compiled the running program.
  #
  #    RubyVM::AbstractSyntaxTree.parse("x = 1 + 2")
  #    # => #<RubyVM::AbstractSyntaxTree::Node:SCOPE@1:0-1:9>
  #
  #  If <tt>keep_script_lines: true</tt> option is provided, the text of the parsed
  #  source is associated with nodes and is available via Node#script_lines.
  #
  #  If <tt>keep_tokens: true</tt> option is provided, Node#tokens are populated.
  #
  #  SyntaxError is raised if the given _string_ is invalid syntax. To overwrite this
  #  behavior, <tt>error_tolerant: true</tt> can be provided. In this case, the parser
  #  will produce a tree where expressions with syntax errors would be represented by
  #  Node with <tt>type=:ERROR</tt>.
  #
  #     root = RubyVM::AbstractSyntaxTree.parse("x = 1; p(x; y=2")
  #     # <internal:ast>:33:in `parse': syntax error, unexpected ';', expecting ')' (SyntaxError)
  #     # x = 1; p(x; y=2
  #     #           ^
  #
  #     root = RubyVM::AbstractSyntaxTree.parse("x = 1; p(x; y=2", error_tolerant: true)
  #     # (SCOPE@1:0-1:15
  #     #  tbl: [:x, :y]
  #     #  args: nil
  #     #  body: (BLOCK@1:0-1:15 (LASGN@1:0-1:5 :x (LIT@1:4-1:5 1)) (ERROR@1:7-1:11) (LASGN@1:12-1:15 :y (LIT@1:14-1:15 2))))
  #     root.children.last.children
  #     # [(LASGN@1:0-1:5 :x (LIT@1:4-1:5 1)),
  #     #  (ERROR@1:7-1:11),
  #     #  (LASGN@1:12-1:15 :y (LIT@1:14-1:15 2))]
  #
  #  Note that parsing continues even after the errored expression.
  #
  def self.parse string, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false
    Primitive.ast_s_parse string, keep_script_lines, error_tolerant, keep_tokens
  end

  #  call-seq:
  #     RubyVM::AbstractSyntaxTree.parse_file(pathname, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false) -> RubyVM::AbstractSyntaxTree::Node
  #
  #   Reads the file from _pathname_, then parses it like ::parse,
  #   returning the root node of the abstract syntax tree.
  #
  #   SyntaxError is raised if _pathname_'s contents are not
  #   valid Ruby syntax.
  #
  #     RubyVM::AbstractSyntaxTree.parse_file("my-app/app.rb")
  #     # => #<RubyVM::AbstractSyntaxTree::Node:SCOPE@1:0-31:3>
  #
  #   See ::parse for explanation of keyword argument meaning and usage.
  def self.parse_file pathname, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false
    Primitive.ast_s_parse_file pathname, keep_script_lines, error_tolerant, keep_tokens
  end

  #  call-seq:
  #     RubyVM::AbstractSyntaxTree.of(proc, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false)   -> RubyVM::AbstractSyntaxTree::Node | nil
  #     RubyVM::AbstractSyntaxTree.of(method, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false) -> RubyVM::AbstractSyntaxTree::Node | nil
  #
  #   Returns the AST node for the given _proc_ or _method_ compiled with
  #   parse.y, or +nil+ if it has no Ruby instruction sequence.
  #
  #   Raises RuntimeError if Prism, the default parser, compiled the code.
  #   Use Proc#syntax_tree or Method#syntax_tree to inspect code compiled
  #   with either parser.
  #
  #   Run these examples with <tt>--parser=parse.y</tt>:
  #
  #     RubyVM::AbstractSyntaxTree.of(proc { 1 + 2 })
  #     # => #<RubyVM::AbstractSyntaxTree::Node:ITER@...>
  #
  #     def hello
  #       puts "hello, world"
  #     end
  #
  #     RubyVM::AbstractSyntaxTree.of(method(:hello))
  #     # => #<RubyVM::AbstractSyntaxTree::Node:DEFN@...>
  #
  #     RubyVM::AbstractSyntaxTree.of(String.instance_method(:size))
  #     # => nil
  #
  #   See ::parse for explanation of keyword argument meaning and usage.
  def self.of body, keep_script_lines: RubyVM.keep_script_lines, error_tolerant: false, keep_tokens: false
    Primitive.ast_s_of body, keep_script_lines, error_tolerant, keep_tokens
  end

  #  call-seq:
  #     RubyVM::AbstractSyntaxTree.node_id_for_backtrace_location(backtrace_location)   -> integer
  #
  #   Returns the node id for the given backtrace location.
  #
  #     begin
  #       raise
  #     rescue =>  e
  #       loc = e.backtrace_locations.first
  #       RubyVM::AbstractSyntaxTree.node_id_for_backtrace_location(loc)
  #     end # => 0
  def self.node_id_for_backtrace_location backtrace_location
    Primitive.node_id_for_backtrace_location backtrace_location
  end

  # RubyVM::AbstractSyntaxTree::Node instances are created by parse methods in
  # RubyVM::AbstractSyntaxTree.
  #
  # This class is MRI specific.
  #
  class Node

    #  call-seq:
    #     node.type -> symbol
    #
    #  Returns the type of this node as a symbol.
    #
    #    root = RubyVM::AbstractSyntaxTree.parse("x = 1 + 2")
    #    root.type # => :SCOPE
    #    lasgn = root.children[2]
    #    lasgn.type # => :LASGN
    #    call = lasgn.children[1]
    #    call.type # => :OPCALL
    def type
      Primitive.ast_node_type
    end

    #  call-seq:
    #     node.first_lineno -> integer
    #
    #  The line number in the source code where this AST's text began.
    def first_lineno
      Primitive.ast_node_first_lineno
    end

    #  call-seq:
    #     node.first_column -> integer
    #
    #  The column number in the source code where this AST's text began.
    def first_column
      Primitive.ast_node_first_column
    end

    #  call-seq:
    #     node.last_lineno -> integer
    #
    #  The line number in the source code where this AST's text ended.
    def last_lineno
      Primitive.ast_node_last_lineno
    end

    #  call-seq:
    #     node.last_column -> integer
    #
    #  The column number in the source code where this AST's text ended.
    def last_column
      Primitive.ast_node_last_column
    end

    #  call-seq:
    #     node.tokens -> array
    #
    #  Returns tokens corresponding to the location of the node.
    #  Returns +nil+ if +keep_tokens+ is not enabled when #parse method is called.
    #
    #    root = RubyVM::AbstractSyntaxTree.parse("x = 1 + 2", keep_tokens: true)
    #    root.tokens # => [[0, :tIDENTIFIER, "x", [1, 0, 1, 1]], [1, :tSP, " ", [1, 1, 1, 2]], ...]
    #    root.tokens.map{_1[2]}.join # => "x = 1 + 2"
    #
    #  Token is an array of:
    #
    #  - id
    #  - token type
    #  - source code text
    #  - location [ first_lineno, first_column, last_lineno, last_column ]
    def tokens
      return nil unless all_tokens

      all_tokens.each_with_object([]) do |token, a|
        loc = token.last
        if ([first_lineno, first_column] <=> [loc[0], loc[1]]) <= 0 &&
           ([last_lineno, last_column]   <=> [loc[2], loc[3]]) >= 0
           a << token
        end
      end
    end

    #  call-seq:
    #     node.all_tokens -> array
    #
    #  Returns all tokens for the input script regardless the receiver node.
    #  Returns +nil+ if +keep_tokens+ is not enabled when #parse method is called.
    #
    #    root = RubyVM::AbstractSyntaxTree.parse("x = 1 + 2", keep_tokens: true)
    #    root.all_tokens # => [[0, :tIDENTIFIER, "x", [1, 0, 1, 1]], [1, :tSP, " ", [1, 1, 1, 2]], ...]
    #    root.children[-1].all_tokens # => [[0, :tIDENTIFIER, "x", [1, 0, 1, 1]], [1, :tSP, " ", [1, 1, 1, 2]], ...]
    def all_tokens
      Primitive.ast_node_all_tokens
    end

    #  call-seq:
    #     node.children -> array
    #
    #  Returns AST nodes under this one.  Each kind of node
    #  has different children, depending on what kind of node it is.
    #
    #  The returned array may contain other nodes or <code>nil</code>.
    def children
      Primitive.ast_node_children
    end

    #  call-seq:
    #     node.inspect -> string
    #
    #  Returns debugging information about this node as a string.
    def inspect
      Primitive.ast_node_inspect
    end

    #  call-seq:
    #     node.node_id -> integer
    #
    #  Returns an internal node_id number.
    #  Note that this is an API for ruby internal use, debugging,
    #  and research. Do not use this for any other purpose.
    #  The compatibility is not guaranteed.
    def node_id
      Primitive.ast_node_node_id
    end

    #  call-seq:
    #     node.script_lines -> array
    #
    #  Returns the original source code as an array of lines.
    #
    #  Note that this is an API for ruby internal use, debugging,
    #  and research. Do not use this for any other purpose.
    #  The compatibility is not guaranteed.
    def script_lines
      Primitive.ast_node_script_lines
    end

    #  call-seq:
    #     node.source -> string
    #
    #  Returns the code fragment that corresponds to this AST.
    #
    #  Note that this is an API for ruby internal use, debugging,
    #  and research. Do not use this for any other purpose.
    #  The compatibility is not guaranteed.
    #
    #  Also note that this API may return an incomplete code fragment
    #  that does not parse; for example, a here document following
    #  an expression may be dropped.
    def source
      lines = script_lines
      if lines
        lines = lines[first_lineno - 1 .. last_lineno - 1]
        lines[-1] = lines[-1].byteslice(0...last_column)
        lines[0] = lines[0].byteslice(first_column..-1)
        lines.join
      else
        nil
      end
    end

    #  call-seq:
    #     node.locations -> array
    #
    #  Returns location objects associated with the AST node.
    #  The returned array contains RubyVM::AbstractSyntaxTree::Location.
    def locations
      Primitive.ast_node_locations
    end
  end

  # RubyVM::AbstractSyntaxTree::Location instances are created by
  # RubyVM::AbstractSyntaxTree::Node#locations.
  #
  # This class is MRI specific.
  #
  class Location

    #  call-seq:
    #     location.first_lineno -> integer
    #
    #  The line number in the source code where this AST's text began.
    def first_lineno
      Primitive.ast_location_first_lineno
    end

    #  call-seq:
    #     location.first_column -> integer
    #
    #  The column number in the source code where this AST's text began.
    def first_column
      Primitive.ast_location_first_column
    end

    #  call-seq:
    #     location.last_lineno -> integer
    #
    #  The line number in the source code where this AST's text ended.
    def last_lineno
      Primitive.ast_location_last_lineno
    end

    #  call-seq:
    #     location.last_column -> integer
    #
    #  The column number in the source code where this AST's text ended.
    def last_column
      Primitive.ast_location_last_column
    end

    #  call-seq:
    #     location.inspect -> string
    #
    #  Returns debugging information about this location as a string.
    def inspect
      Primitive.ast_location_inspect
    end
  end
end

class RubyVM::InstructionSequence
  #  call-seq:
  #     iseq.syntax_tree -> Ruby::Prism::Node | RubyVM::AbstractSyntaxTree::Node | nil
  #
  #  Returns the AST node that this instruction sequence was compiled from,
  #  by re-parsing the source with the same parser that compiled it: a
  #  Ruby::Prism::Node if it was compiled by prism, or a
  #  RubyVM::AbstractSyntaxTree::Node if it was compiled by parse.y.
  #
  #  For a block, the block node is returned (a Ruby::Prism::BlockNode, or a
  #  +SCOPE+ node with parse.y), not the method call the block is passed to.
  #  That is, the node covers the code from <tt>{</tt> or +do+, consistently
  #  with Proc#source_range.
  #
  #  Returns +nil+ whenever the node cannot be retrieved reliably. For
  #  example: the source is not available (such as eval'ed code without
  #  RubyVM.keep_script_lines enabled), or the source file has been modified
  #  since it was compiled.
  #
  #  The node is a Ruby::Prism::Node, not a node of the prism gem:
  #  Ruby::Prism is the parser built into the interpreter, so the returned
  #  tree always corresponds to the running code regardless of which
  #  version of the prism gem is installed.
  #
  #  This method is experimental and might change without notice.
  def syntax_tree
    source_hash = self.source_hash
    return nil unless source_hash

    # When the source is kept in memory (RubyVM.keep_script_lines), use it
    # instead of the file. This also works for eval'ed code.
    if (lines = script_lines)
      source = lines.join
    else
      path = absolute_path
      return nil unless path && File.file?(path)
    end

    node_id = self.node_id
    if Primitive.iseq_compiled_by_prism_p
      # Ruby::Prism is the parser built into the interpreter, i.e., the very
      # parser that parsed the source of this instruction sequence, so
      # node_id always corresponds. The prism gem (if any) is not involved.
      result = source ? Ruby::Prism.parse(source, version: "current") : Ruby::Prism.parse_file(path, version: "current")
      return nil unless result.success?

      # The instruction sequence stores a checksum of 0 as 1, because a source
      # hash of 0 means that there is no source hash (see pm_parse_process).
      checksum = result.source.checksum
      checksum = 1 if checksum == 0
      return nil if checksum != source_hash

      root = result.value
    else
      begin
        root = source ? RubyVM::AbstractSyntaxTree.parse(source, keep_script_lines: true) :
                        RubyVM::AbstractSyntaxTree.parse_file(path, keep_script_lines: true)
      rescue SyntaxError
        # The source has been modified into invalid Ruby.
        return nil
      end
      return nil unless Primitive.ast_node_source_hash(root) == source_hash

      node = Primitive.ast_node_find(root, node_id)
      # A block iseq refers to the ITER node, which also covers the method call.
      # Return the SCOPE node of the block instead, like BlockNode for prism.
      node = node.children[1] if node&.type == :ITER
      return node
    end

    return root if root.node_id == node_id

    queue = [root]
    while (node = queue.shift)
      node.compact_child_nodes.each do |child|
        return child if child.node_id == node_id
        queue << child
      end
    end

    nil
  end
end

class Proc
  #  call-seq:
  #     prc.syntax_tree -> Ruby::Prism::Node | RubyVM::AbstractSyntaxTree::Node | nil
  #
  #  Returns the AST node that this proc was compiled from. See
  #  RubyVM::InstructionSequence#syntax_tree for details and for when +nil+
  #  is returned.
  #
  #  This method is experimental and might change without notice.
  def syntax_tree
    RubyVM::InstructionSequence.of(self)&.syntax_tree
  end
end

class Method
  #  call-seq:
  #     meth.syntax_tree -> Ruby::Prism::Node | RubyVM::AbstractSyntaxTree::Node | nil
  #
  #  Returns the AST node that this method was compiled from. Returns
  #  +nil+ for methods not written in Ruby. See
  #  RubyVM::InstructionSequence#syntax_tree for other cases where +nil+ is
  #  returned.
  #
  #  This method is experimental and might change without notice.
  def syntax_tree
    RubyVM::InstructionSequence.of(self)&.syntax_tree
  end
end

class UnboundMethod
  #  call-seq:
  #     meth.syntax_tree -> Ruby::Prism::Node | RubyVM::AbstractSyntaxTree::Node | nil
  #
  #  Returns the AST node that this method was compiled from. Returns
  #  +nil+ for methods not written in Ruby. See
  #  RubyVM::InstructionSequence#syntax_tree for other cases where +nil+ is
  #  returned.
  #
  #  This method is experimental and might change without notice.
  def syntax_tree
    RubyVM::InstructionSequence.of(self)&.syntax_tree
  end
end

class Thread::Backtrace::Location
  #  call-seq:
  #     location.syntax_tree -> Ruby::Prism::Node | RubyVM::AbstractSyntaxTree::Node | nil
  #
  #  Returns the AST node at this location, by re-parsing the source file. See
  #  RubyVM::InstructionSequence#syntax_tree for when +nil+ is returned.
  #
  #  This method is experimental and might change without notice.
  def syntax_tree
    iseq = Primitive.iseq_of_backtrace_location(self)
    return nil unless iseq

    node_id = Primitive.node_id_for_backtrace_location(self)
    return nil unless node_id

    scope = iseq.syntax_tree
    return nil unless scope

    # The location is the iseq itself, e.g., for an ArgumentError raised when
    # calling a lambda. With parse.y, the node_id is then the one of the ITER
    # node, which is not inside the SCOPE node returned for a block.
    return scope if node_id == iseq.node_id

    if scope.is_a?(RubyVM::AbstractSyntaxTree::Node)
      return Primitive.ast_node_find(scope, node_id)
    end

    queue = [scope]
    while (node = queue.shift)
      node.compact_child_nodes.each do |child|
        return child if child.node_id == node_id
        queue << child
      end
    end

    nil
  end
end
