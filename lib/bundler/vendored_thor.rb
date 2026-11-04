# frozen_string_literal: true

module Bundler
  # Define it first, or requiring this file directly re-enters the autoload of Thor in bundler.rb.
  class Thor; end

  def self.require_thor_actions
    require_relative "vendor/thor/lib/thor/actions"
  end
end
require_relative "vendor/thor/lib/thor"
