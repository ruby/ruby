require 'mspec/guards/guard'

class RegexpEngineGuard < SpecGuard
  # The name of the regular expression engine of the implementation, as
  # Ruby::REGEXP_ENGINE gives it ("onigmo" or "naraku" on CRuby), or nil if
  # the implementation does not tell.
  def self.engine
    Ruby::REGEXP_ENGINE if defined?(Ruby::REGEXP_ENGINE)
  end

  def self.engine?(*names)
    current = engine
    !current.nil? && names.any? { |name| name.to_s == current }
  end

  def match?
    RegexpEngineGuard.engine?(*@parameters)
  end
end

# Runs the specs in the block only if the regular expression engine of the
# implementation is one of the given engines. This separates the specs of the
# behavior that differs between the engines, such as a pattern that one engine
# accepts and the other rejects. On an implementation without
# Ruby::REGEXP_ENGINE, the block does not run.
#
# Usage example:
#
#   regexp_engine_is :naraku do
#     # specs for the behavior with Naraku
#   end
#
def regexp_engine_is(*engines, &block)
  RegexpEngineGuard.new(*engines).run_if(:regexp_engine_is, &block)
end

# Runs the specs in the block unless the regular expression engine of the
# implementation is one of the given engines. On an implementation without
# Ruby::REGEXP_ENGINE, the block runs.
def regexp_engine_is_not(*engines, &block)
  RegexpEngineGuard.new(*engines).run_unless(:regexp_engine_is_not, &block)
end
