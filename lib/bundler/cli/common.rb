# frozen_string_literal: true

module Bundler
  module CLI::Common
    # Validates the `--cooldown` flag and makes it the setting for this
    # command. Every command that takes the flag goes through here, so they
    # share one reading of the value.
    def self.configure_cooldown(options)
      value = options[:cooldown]

      validate_cooldown!(value)
      Bundler.settings.set_command_option_if_given :cooldown, value
    end

    def self.validate_cooldown!(value)
      # Without the flag the config files, BUNDLE_COOLDOWN and the gemrc
      # setting decide, and those only warn, so a typo left in a config file
      # keeps the command usable.
      return warn_invalid_cooldown_setting if value.nil?
      return if value.is_a?(Integer) && value >= 0
      raise InvalidOption, "Expected `--cooldown` to be a non-negative integer, got #{value.inspect}"
    end

    # A cooldown value that cannot be read as a non-negative integer takes no
    # part in the resolution, so say so rather than letting the protection
    # lapse quietly. The RubyGems `:cooldown:` setting feeds the same
    # resolution and is checked in Bundler::Settings#rubygems_cooldown, where
    # reading it is already being paid for.
    def self.warn_invalid_cooldown_setting
      require "rubygems/cooldown_settings"

      value = Bundler.settings.locations(:cooldown).values.first
      return unless Gem::CooldownSettings.invalid?(value)

      Bundler.ui.warn Gem::CooldownSettings.invalid_message(value, "Bundler's configuration")
    end

    def self.output_post_install_messages(messages)
      return if Bundler.settings["ignore_messages"]
      messages.to_a.each do |name, msg|
        print_post_install_message(name, msg) unless Bundler.settings["ignore_messages.#{name}"]
      end
    end

    def self.print_post_install_message(name, msg)
      Bundler.ui.confirm "Post-install message from #{name}:"
      Bundler.ui.info msg
    end

    def self.output_cooldown_skipped_summary(definition = Bundler.definition)
      skipped = definition.cooldown_skipped
      return if skipped.empty?

      Bundler.ui.info "The following gem versions were skipped by the cooldown setting:"
      skipped.each do |entry|
        days = entry[:available_in_days]
        Bundler.ui.info "  * #{entry[:name]} #{entry[:version]} (available in #{days} #{days == 1 ? "day" : "days"}), resolved #{entry[:resolved]} instead"
      end
    end

    def self.output_fund_metadata_summary
      return if Bundler.settings["ignore_funding_requests"]
      definition = Bundler.definition
      current_dependencies = definition.requested_dependencies
      current_specs = definition.specs

      count = current_dependencies.count {|dep| current_specs[dep.name].first.metadata.key?("funding_uri") }

      return if count.zero?

      intro = count > 1 ? "#{count} installed gems you directly depend on are" : "#{count} installed gem you directly depend on is"
      message = "#{intro} looking for funding.\n  Run `bundle fund` for details"
      Bundler.ui.info message
    end

    def self.output_without_groups_message(command)
      return if Bundler.settings[:without].empty?
      groups = Bundler.settings[:without] - Bundler.definition.requested_groups
      return if groups.empty?
      Bundler.ui.confirm without_groups_message(command, groups)
    end

    def self.without_groups_message(command, groups)
      command_in_past_tense = command == :install ? "installed" : "updated"
      exceptions = gems_installed_despite_exclusion(groups)
      message = "Gems in the #{verbalize_groups(groups)} were not #{command_in_past_tense}"
      return "#{message}." if exceptions.empty?

      reasons = exceptions.group_by {|_, included_groups| included_groups }.map do |included_groups, gems|
        pronoun = gems.size == 1 ? "it is" : "they are"
        "#{verbalize_list(gems.map(&:first))} because #{pronoun} also part of the non-excluded #{verbalize_groups(included_groups)}"
      end
      "#{message}, except for #{[reasons[0...-1].join(", "), reasons[-1]].reject(&:empty?).join(", and ")}."
    end

    # Gems that belong to one of the excluded groups, but are still installed
    # because they also belong to a group that is not excluded. Without this,
    # the "Gems in the group ... were not installed" message is not accurate.
    # The groups and dependencies are selected the same way the installer does.
    def self.gems_installed_despite_exclusion(groups)
      definition = Bundler.definition
      requested_groups = definition.requested_groups
      definition.current_dependencies.group_by(&:name).filter_map do |name, dependencies|
        gem_groups = dependencies.flat_map(&:groups).uniq
        included_groups = gem_groups & requested_groups
        next if included_groups.empty? || !gem_groups.intersect?(groups)

        [name, included_groups]
      end
    end

    def self.verbalize_groups(groups)
      "#{groups.size == 1 ? "group" : "groups"} #{verbalize_list(groups)}"
    end

    def self.verbalize_list(items)
      quoted_items = items.map {|item| "'#{item}'" }
      [quoted_items[0...-1].join(", "), quoted_items[-1..-1]].
        reject {|s| s.to_s.empty? }.join(" and ")
    end

    def self.select_spec(name, regex_match = nil)
      specs = []
      regexp = Regexp.new(name) if regex_match

      Bundler.definition.specs.each do |spec|
        return spec if spec.name == name
        specs << spec if regexp && spec.name.match?(regexp)
      end

      default_spec = default_gem_spec(name)
      specs << default_spec if default_spec

      case specs.count
      when 0
        dep_in_other_group = Bundler.definition.current_dependencies.find {|dep|dep.name == name }

        if dep_in_other_group
          raise GemNotFound, "Could not find gem '#{name}', because it's in the #{verbalize_groups(dep_in_other_group.groups)}, configured to be ignored."
        else
          raise GemNotFound, gem_not_found_message(name, Bundler.definition.dependencies)
        end
      when 1
        specs.first
      else
        ask_for_spec_from(specs)
      end
    rescue RegexpError
      raise GemNotFound, gem_not_found_message(name, Bundler.definition.dependencies)
    end

    def self.select_spec_with_match_type(name, options)
      select_spec(name, options["exact-match"] ? nil : :regex_match)
    end

    def self.default_gem_spec(name)
      gem_spec = Gem::Specification.find_all_by_name(name).last
      gem_spec if gem_spec&.default_gem?
    end

    def self.ask_for_spec_from(specs)
      specs.each_with_index do |spec, index|
        Bundler.ui.info "#{index.succ} : #{spec.name}", true
      end
      Bundler.ui.info "0 : - exit -", true

      num = Bundler.ui.ask("> ").to_i
      num > 0 ? specs[num - 1] : nil
    end

    def self.gem_not_found_message(missing_gem_name, alternatives)
      message = "Could not find gem '#{missing_gem_name}'."
      alternate_names = alternatives.map {|a| a.respond_to?(:name) ? a.name : a }
      if alternate_names.include?(missing_gem_name.downcase)
        message += "\nDid you mean '#{missing_gem_name.downcase}'?"
      elsif defined?(DidYouMean::SpellChecker)
        suggestions = DidYouMean::SpellChecker.new(dictionary: alternate_names).correct(missing_gem_name)
        message += "\nDid you mean #{word_list(suggestions)}?" unless suggestions.empty?
      end
      message
    end

    def self.ensure_all_gems_in_lockfile!(names, locked_gems = Bundler.locked_gems)
      return unless locked_gems

      locked_names = locked_gems.specs.map(&:name).uniq
      names.-(locked_names).each do |g|
        raise GemNotFound, gem_not_found_message(g, locked_names)
      end
    end

    def self.configure_gem_version_promoter(definition, options)
      patch_level = patch_level_options(options)
      patch_level << :patch if patch_level.empty? && Bundler.settings[:prefer_patch]
      raise InvalidOption, "Provide only one of the following options: #{patch_level.join(", ")}" unless patch_level.length <= 1

      definition.gem_version_promoter.tap do |gvp|
        gvp.level = patch_level.first || :major
        gvp.strict = options[:strict] || options["filter-strict"]
        gvp.pre = options[:pre]
      end
    end

    def self.patch_level_options(options)
      [:major, :minor, :patch].select {|v| options.keys.include?(v.to_s) }
    end

    def self.clean_after_install?
      clean = Bundler.settings[:clean]
      return clean unless clean.nil?
      clean ||= Bundler.feature_flag.bundler_5_mode? && Bundler.settings[:path].nil?
      clean &&= !Bundler.use_system_gems?
      clean
    end

    # `bundle cache` copies the gem files out of the cache after installing, so
    # it asks to be skipped here and prunes once it is done.
    def self.prune(options = {})
      return if options["skip-prune"]

      categories = Bundler.settings[:prune]
      Bundler.load.prune(categories) unless categories.empty?
    end

    def self.word_list(words)
      if words.empty?
        return ""
      end

      words = words.map {|word| "'#{word}'" }

      if words.length == 1
        return words[0]
      end

      [words[0..-2].join(", "), words[-1]].join(" or ")
    end
  end
end
