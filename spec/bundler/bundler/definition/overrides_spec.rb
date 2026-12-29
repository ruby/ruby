# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Definition, "#to_lock with overrides" do
  let(:index) do
    build_index do
      gem "myrack", %w[0.9.1 1.0.0]
      gem "myrack_middleware", "1.0" do
        dep "myrack", "0.9.1"
      end
    end
  end

  it "locks the generic platform when a transitive dependency is overridden outside the parent's requirement" do
    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index, materialize: true)
        source "https://gem.repo1"
        override "myrack", version: "= 1.0.0"
        gem "myrack_middleware"
      G
    end

    expect(locked).to include("PLATFORMS\n  ruby\n  x86_64-linux\n")
  end

  it "records every override in a sorted OVERRIDES section, one line per field" do
    locked = lock_definition(<<~G, index, materialize: true)
      source "https://gem.repo1"
      override :all, required_ruby_version: :ignore_upper
      override "myrack", with: nil, in: "myrack_middleware"
      override "rails", version: ">=3", required_rubygems_version: nil
      gem "myrack_middleware"
    G

    expect(locked).to include(<<~L)
      OVERRIDES
        "myrack", with: nil, in: "myrack_middleware"
        "rails", required_rubygems_version: nil
        "rails", version: ">= 3"
        :all, required_ruby_version: :ignore_upper
    L
  end

  it "writes no OVERRIDES section when the Gemfile has no overrides" do
    locked = lock_definition(<<~G, index, materialize: true)
      source "https://gem.repo1"
      gem "myrack"
    G

    expect(locked).not_to include("OVERRIDES")
  end

  it "records an added override without moving locked versions, and drops it when removed" do
    locked = lock_definition(<<~G, index, materialize: true)
      source "https://gem.repo1"
      gem "myrack"
    G

    expect(locked).to include("myrack (1.0.0)")

    locked = lock_definition(<<~G, index, lockfile: locked, materialize: true)
      source "https://gem.repo1"
      override "myrack", required_ruby_version: :ignore_upper
      gem "myrack"
    G

    expect(locked).to include("OVERRIDES\n  \"myrack\", required_ruby_version: :ignore_upper\n")
    expect(locked).to include("myrack (1.0.0)")

    locked = lock_definition(<<~G, index, lockfile: locked, materialize: true)
      source "https://gem.repo1"
      gem "myrack"
    G

    expect(locked).not_to include("OVERRIDES")
    expect(locked).to include("myrack (1.0.0)")
  end

  it "lets the resolver pick a gem whose required_ruby_version excludes the current Ruby with :ignore_upper" do
    index = build_index do
      gem "needs_old_ruby", "1.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      override "needs_old_ruby", required_ruby_version: :ignore_upper
      gem "needs_old_ruby"
    G

    expect(locked).to include("needs_old_ruby (1.0)")
  end

  it "lets the resolver pick the gem with required_ruby_version: nil" do
    index = build_index do
      gem "needs_old_ruby", "1.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      override "needs_old_ruby", required_ruby_version: nil
      gem "needs_old_ruby"
    G

    expect(locked).to include("needs_old_ruby (1.0)")
  end

  it "applies to a transitive dependency's required_ruby_version" do
    index = build_index do
      gem "needs_old_ruby", "1.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
      gem "wraps_old", "1.0" do
        dep "needs_old_ruby", ">= 0"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      override "needs_old_ruby", required_ruby_version: :ignore_upper
      gem "wraps_old"
    G

    expect(locked).to include("needs_old_ruby (1.0)")
    expect(locked).to include("wraps_old (1.0)")
  end

  it "preserves the locked version when a metadata override is added without bundle update" do
    index = build_index do
      gem "selectable", "1.0"
      gem "selectable", "2.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      gem "selectable"
    G

    expect(locked).to include("selectable (1.0)")

    locked = lock_definition(<<~G, index, lockfile: locked)
      source "https://gem.repo2"
      override "selectable", required_ruby_version: :ignore_upper
      gem "selectable"
    G

    expect(locked).to include("selectable (1.0)")

    locked = lock_definition(<<~G, index, lockfile: locked, unlock: { gems: ["selectable"] }, materialize: true)
      source "https://gem.repo2"
      override "selectable", required_ruby_version: :ignore_upper
      gem "selectable"
    G

    expect(locked).to include("selectable (2.0)")
  end

  it "lets the resolver pick a gem whose required_rubygems_version excludes the current RubyGems with :ignore_upper" do
    index = build_index do
      gem "needs_old_rubygems", "1.0" do
        self.required_rubygems_version = "< #{Gem.rubygems_version}"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      override "needs_old_rubygems", required_rubygems_version: :ignore_upper
      gem "needs_old_rubygems"
    G

    expect(locked).to include("needs_old_rubygems (1.0)")
  end

  it "applies required_ruby_version: :ignore_upper to every gem" do
    index = build_index do
      gem "needs_old_ruby_a", "1.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
      gem "needs_old_ruby_b", "1.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      override :all, required_ruby_version: :ignore_upper
      gem "needs_old_ruby_a"
      gem "needs_old_ruby_b"
    G

    expect(locked).to include("needs_old_ruby_a (1.0)")
    expect(locked).to include("needs_old_ruby_b (1.0)")
  end

  it "preserves locked versions when an :all metadata override is added without bundle update" do
    index = build_index do
      gem "selectable", "1.0"
      gem "selectable", "2.0" do
        self.required_ruby_version = "< #{Gem.ruby_version}"
      end
    end

    locked = lock_definition(<<~G, index)
      source "https://gem.repo2"
      gem "selectable"
    G

    expect(locked).to include("selectable (1.0)")

    # :all override alone does not pre-unlock locked specs; narrow change
    # should not trigger unrelated lockfile churn.
    locked = lock_definition(<<~G, index, lockfile: locked)
      source "https://gem.repo2"
      override :all, required_ruby_version: :ignore_upper
      gem "selectable"
    G

    expect(locked).to include("selectable (1.0)")

    # bundle update opts the user into re-resolution under the override.
    locked = lock_definition(<<~G, index, lockfile: locked, unlock: { gems: ["selectable"] }, materialize: true)
      source "https://gem.repo2"
      override :all, required_ruby_version: :ignore_upper
      gem "selectable"
    G

    expect(locked).to include("selectable (2.0)")
  end

  it "keeps the override when adding a platform" do
    index = build_index do
      gem "b", "1.0"
      gem "b", "2.0"
      gem "c", %w[1.0 2.0]
      gem "a", "1.0" do
        dep "b", "< 2"
      end
      gem "top", "1.0" do
        dep "a", ">= 0"
      end
      gem "d", "1.0" do
        dep "b", ">= 0"
      end
    end

    locked = lock_definition(<<~G, index, materialize: true)
      source "https://gem.repo2"
      override "b", with: "c", in: "a"
      gem "a"
    G

    locked = lock_definition(<<~G, index, lockfile: locked) {|definition| definition.add_platform(Gem::Platform.new("x86_64-linux")) }
      source "https://gem.repo2"
      override "b", with: "c", in: "a"
      gem "a"
    G

    expect(locked).to include("x86_64-linux")
    expect(locked).not_to match(/^    b \(/)
  end

  it "locks the generic platform when a dependency is replaced" do
    index = build_index do
      gem "b", "1.0"
      gem "b", "2.0"
      gem "c", %w[1.0 2.0]
      gem "a", "1.0" do
        dep "b", "< 2"
      end
      gem "top", "1.0" do
        dep "a", ">= 0"
      end
      gem "d", "1.0" do
        dep "b", ">= 0"
      end
    end

    locked = simulate_platform "x86_64-linux" do
      lock_definition(<<~G, index, materialize: true)
        source "https://gem.repo2"
        override "b", with: "c", in: "a"
        gem "a"
      G
    end

    expect(locked).to include("PLATFORMS\n  ruby\n  x86_64-linux\n")
  end
end
