# rbs_inline: enabled
# frozen_string_literal: true

module Lrama
  # Keeps compiled code of Ruby files in a file so that the next run of lrama
  # does not compile them again. Most of the time to load lrama and libraries
  # it requires is spent in compiling them.
  #
  # This is used only when the environment variable LRAMA_ISEQ_CACHE names a
  # directory, and only on CRuby. The cache is loaded as code, so a directory
  # which belongs to another user or which everyone can write to is not used.
  #
  # An entry of the cache is used as long as size and modification time of
  # the file are the same. The cache is rewritten when a file is compiled.
  module ISeqCache
    # Bump this when the format of the cache file changes.
    FORMAT = 1 #: Integer

    # @rbs!
    #   type entry = [Integer, Integer, String]
    #
    #   self.@path: String?
    #   self.@entries: Hash[String, entry]
    #   self.@dirty: bool

    @path = nil
    @entries = {}
    @dirty = false

    class << self
      # Starts to use the cache in the directory for files which are required from now on.
      #
      # @rbs (String dir) -> bool
      def enable(dir)
        return false unless available? && trusted_directory?(dir)

        @path = File.join(dir, "lrama-#{signature}.iseq")
        @entries = read
        @dirty = false
        hook = self
        RubyVM::InstructionSequence.define_singleton_method(:load_iseq) { |path| hook.load(path) }
        at_exit { hook.save }
        true
      end

      # Returns the compiled code of the file. `require` compiles the file when nil is returned.
      #
      # @rbs (String path) -> RubyVM::InstructionSequence?
      def load(path)
        stat = File.stat(path)
        mtime = stat.mtime.to_i * 1_000_000_000 + stat.mtime.nsec
        entry = @entries[path]
        if entry && entry[0] == stat.size && entry[1] == mtime
          return RubyVM::InstructionSequence.load_from_binary(entry[2])
        end

        iseq = RubyVM::InstructionSequence.compile_file(path)
        @entries[path] = [stat.size, mtime, iseq.to_binary]
        @dirty = true
        iseq
      rescue StandardError, ScriptError, NotImplementedError
        # Let `require` deal with the file.
        nil
      end

      # Writes the cache if a file was compiled.
      #
      # @rbs () -> void
      def save
        path = @path
        return unless path && @dirty

        @dirty = false
        dir = File.dirname(path)
        Dir.mkdir(dir) unless File.directory?(dir)
        # Forget the files which are gone.
        @entries.select! { |file, _| File.file?(file) }
        temporary = "#{path}.#{Process.pid}.tmp"
        File.binwrite(temporary, Marshal.dump([FORMAT, @entries]))
        File.rename(temporary, path)
      rescue SystemCallError
        # The cache is only for speed.
        File.unlink(temporary) if temporary && File.exist?(temporary)
      end

      private

      # @rbs () -> bool
      def available?
        return false unless RUBY_ENGINE == "ruby" && defined?(RubyVM::InstructionSequence)
        return false unless RubyVM::InstructionSequence.respond_to?(:load_from_binary)
        # Leave the hook to who defined it, for example Bootsnap.
        return false if RubyVM::InstructionSequence.respond_to?(:load_iseq)
        # Compiled code in the cache does not count lines.
        return false if defined?(Coverage) && Coverage.respond_to?(:running?) && Coverage.running?

        true
      end

      # The cache is loaded as code, and written to a file whose name can be
      # guessed, so the directory must not be writable by anyone else. A
      # directory which does not exist is created when the cache is written.
      #
      # @rbs (String dir) -> bool
      def trusted_directory?(dir)
        return true unless File.exist?(dir)

        stat = File.stat(dir)
        stat.directory? && stat.owned? && !stat.world_writable?
      rescue SystemCallError
        false
      end

      # Compiled code depends on the interpreter.
      #
      # @rbs () -> String
      def signature
        [RUBY_VERSION, RUBY_PATCHLEVEL, RUBY_REVISION, RUBY_PLATFORM].join("-").gsub(/[^-.\w]/, "_")
      end

      # @rbs () -> Hash[String, entry]
      def read
        path = @path
        return {} unless path && File.file?(path)

        stat = File.stat(path)
        # Do not run what someone else may have written.
        return {} unless stat.owned? && !stat.world_writable?

        format, entries = Marshal.load(File.binread(path))
        format == FORMAT && entries.is_a?(Hash) ? entries : {}
      rescue StandardError
        {}
      end
    end
  end
end
