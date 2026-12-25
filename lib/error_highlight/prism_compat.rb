# frozen_string_literal: true

module ErrorHighlight
  module PrismCompat
    COMPATIBLE =
      if defined?(Ruby::Prism)
        Prism = Ruby::Prism

        # Ruby::Prism is the exact parser used to compile the ISEQs.
        true
      else
        require "prism"
        Prism = ::Prism

        # From Prism's docs/ast_version.md. CRuby backports can change node IDs
        # without changing Prism::VERSION. Each pair gives the first patch
        # release in the series that uses that AST version. Prerelease builds
        # (RUBY_PATCHLEVEL == -1) can report the final RUBY_VERSION while
        # still using an earlier parser.
        CRUBY_AST_VERSIONS = {
          "3.4" => [[0, 4], [2, 6], [3, 8], [5, 9], [6, 10], [8, 11], [10, 14]],
          "4.0" => [[0, 12], [2, 13]],
        }.freeze
        private_constant :CRUBY_AST_VERSIONS

        PRISM_AST_VERSIONS = {
          "1.0.0" => 1,
          "1.1.0" => 2,
          "1.2.0" => 3,
          "1.3.0" => 4,
          "1.3.1" => 5,
          "1.3.2" => 5,
          "1.4.0" => 7,
          "1.5.0" => 10,
          "1.5.1" => 10,
          "1.5.2" => 11,
          "1.6.0" => 11,
          "1.7.0" => 12,
          "1.8.0" => 12,
          "1.8.1" => 13,
          "1.8.2" => 13,
          "1.9.0" => 12,
          "2.0.0.rc1" => 15,
          "2.0.0.rc2" => 16,
          "2.0.0" => 16,
          "2.1.0" => 16,
          "2.2.0" => 17,
        }.freeze
        private_constant :PRISM_AST_VERSIONS

        if RUBY_ENGINE == "ruby" && Prism::BACKEND == :CEXT
          # The native extension defines VERSION. A dynamically loaded extension
          # records its absolute path at line 0. For the built-in extension,
          # CRuby reports "prism/prism.so" or the Ruby line that required it.
          file, line = Prism.const_source_location(:VERSION)
          builtin = file == "prism/prism.so" || line&.positive?
        end

        series, _, patch = RUBY_VERSION.rpartition(".")
        if RUBY_ENGINE != "ruby"
          # Backtrace node IDs come from RubyVM::AbstractSyntaxTree on CRuby.
          false
        elsif builtin
          # The bundled parser gained node IDs in Prism 1.0.0.
          Prism::Node.method_defined?(:node_id)
        elsif RUBY_PATCHLEVEL >= 0 && (versions = CRUBY_AST_VERSIONS[series])
          patch_number = patch.to_i
          _, cruby_ast_version = versions.reverse_each.find { |first_patch, _| first_patch <= patch_number }
          prism_ast_version = defined?(Prism::AST_VERSION) ? Prism::AST_VERSION : PRISM_AST_VERSIONS[Prism::VERSION]
          cruby_ast_version == prism_ast_version
        else
          false
        end
      end

    private_constant :COMPATIBLE

    def self.compatible?
      COMPATIBLE
    end
  end
end
