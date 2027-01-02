# frozen_string_literal: true

module RegexpEngineSupport
  module_function

  # Whether new Regexp objects in this process are compiled by Onigawara, as selected by --regexp-engine=onigawara or the configured default.
  def onigawara_engine?
    RUBY_DESCRIPTION.include?(" +ONIGAWARA")
  end

  # Whether this ruby was built with Onigawara at all.
  def onigawara_engine_available?
    RbConfig::CONFIG.fetch("ONIGAWARA_SUPPORT", "no") != "no"
  end
end
