# frozen_string_literal: true

# Ruby loads this file instead of its own RubyGems in the processes that specs
# spawn under RGV=<tag>. It puts the tag's lib dir where Ruby keeps RubyGems, so
# that the files the Bundler gem ships itself win, as with an installed RubyGems.

require "rbconfig"

RbConfig::CONFIG.values_at("sitelibdir", "vendorlibdir").compact.each do |dir|
  installed = File.join(dir, "rubygems.rb")
  abort "RGV=<tag> does not work with the RubyGems installed at #{installed}" if File.exist?(installed)
end

lib = ENV["BUNDLER_SPEC_RUBYGEMS_LIB"]
$LOAD_PATH.delete(__dir__)
$LOAD_PATH.insert($LOAD_PATH.index(RbConfig::CONFIG["rubylibdir"]), lib)

require "#{lib}/rubygems.rb"

require_relative "../rubygems_version_manager"
RubygemsVersionManager.new(lib).assert_system_features_not_loaded!
