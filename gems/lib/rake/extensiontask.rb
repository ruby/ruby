require "rake/tasklib" unless defined?(Rake::TaskLib)

module Rake
  class ExtensionTask < TaskLib
    attr_reader :name, :tmp_dir

    def initialize(name = nil, ...)
      @name = name
      @tmp_dir = "tmp"

      task :compile do |args|
        puts "Dummy `compile` task defined in #{__FILE__}"
        puts "#{args.name} => #{args.prereqs.join(' ')}"
      end
    end

    def lib_dir; end
  end
end
