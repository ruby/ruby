# frozen_string_literal: true

module Spec
  module Permissions
    def with_umask(new_umask)
      old_umask = File.umask(new_umask)
      yield if block_given?
    ensure
      File.umask(old_umask)
    end

    def skip_if_root
      skip "running as root bypasses file permission checks" if Process.uid.zero? && !Gem.win_platform?
    end
  end
end
