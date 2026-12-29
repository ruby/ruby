# frozen_string_literal: true

require "bundler/lockfile_parser"

Bundler::TestCase.describe Bundler::LockfileParser do
  let(:lockfile_contents) { <<~L }
    GIT
      remote: https://github.com/alloy/peiji-san.git
      revision: eca485d8dc95f12aaec1a434b49d295c7e91844b
      specs:
        peiji-san (1.2.0)

    GEM
      remote: https://rubygems.org/
      specs:
        rake (10.3.2)

    PLATFORMS
      ruby

    DEPENDENCIES
      peiji-san!
      rake

    CHECKSUMS
      rake (10.3.2) sha256=814828c34f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e8

    RUBY VERSION
       ruby 2.1.3p242

    BUNDLED WITH
       1.12.0.rc.2
  L

  describe ".sections_in_lockfile" do
    it "returns the attributes" do
      attributes = described_class.sections_in_lockfile(lockfile_contents)
      expect(attributes.tally).to eq([
        "BUNDLED WITH", "CHECKSUMS", "DEPENDENCIES", "GEM", "GIT", "PLATFORMS", "RUBY VERSION"
      ].tally)
    end
  end

  describe ".unknown_sections_in_lockfile" do
    let(:lockfile_contents) { <<~L }
      UNKNOWN ATTR

      UNKNOWN ATTR 2
        random contents
    L

    it "returns the unknown attributes" do
      attributes = described_class.unknown_sections_in_lockfile(lockfile_contents)
      expect(attributes.tally).to eq(["UNKNOWN ATTR", "UNKNOWN ATTR 2"].tally)
    end
  end

  describe "OVERRIDES" do
    it "is a known section that no Bundler version ignores" do
      expect(described_class::KNOWN_SECTIONS).to include(described_class::OVERRIDES)
      expect(described_class.unknown_sections_in_lockfile("OVERRIDES\n  :all, required_ruby_version: nil\n")).to be_empty
      expect(described_class.sections_to_ignore(Gem::Version.create("4.0.0"))).not_to include(described_class::OVERRIDES)
      expect(described_class.sections_to_ignore(nil)).not_to include(described_class::OVERRIDES)
    end
  end

  describe ".sections_to_ignore" do
    subject { described_class.sections_to_ignore(base_version) }

    context "with a nil base version" do
      let(:base_version) { nil }

      it "returns the same as > 1.0" do
        expect(subject.tally).to eq([
          described_class::BUNDLED, described_class::CHECKSUMS, described_class::CONTENT_ADDRESSES, described_class::RUBY_ABIS, described_class::RUBY, described_class::PLUGIN
        ].tally)
      end
    end

    context "with a prerelease base version" do
      let(:base_version) { Gem::Version.create("1.11.0.rc.1") }

      it "returns the same as for the release version" do
        expect(subject.tally).to eq([
          described_class::CHECKSUMS, described_class::CONTENT_ADDRESSES, described_class::RUBY_ABIS, described_class::RUBY, described_class::PLUGIN
        ].tally)
      end
    end

    context "with a current version" do
      let(:base_version) { Gem::Version.create(Bundler::VERSION) }

      it "returns an empty array" do
        expect(subject).to eq([])
      end
    end

    context "with a future version" do
      let(:base_version) { Gem::Version.create("5.5.5") }

      it "returns an empty array" do
        expect(subject).to eq([])
      end
    end
  end

  describe "#initialize" do
    before { ENV["BUNDLE_GEMFILE"] = bundled_app("gems.rb").to_s }
    subject { described_class.new(lockfile_contents) }

    let(:sources) do
      [Bundler::Source::Git.new("uri" => "https://github.com/alloy/peiji-san.git", "revision" => "eca485d8dc95f12aaec1a434b49d295c7e91844b"),
       Bundler::Source::Rubygems.new("remotes" => ["https://rubygems.org"])]
    end
    let(:dependencies) do
      {
        "peiji-san" => Bundler::Dependency.new("peiji-san", ">= 0"),
        "rake" => Bundler::Dependency.new("rake", ">= 0"),
      }
    end
    let(:specs) do
      [
        Bundler::LazySpecification.new("peiji-san", v("1.2.0"), Gem::Platform::RUBY),
        Bundler::LazySpecification.new("rake", v("10.3.2"), Gem::Platform::RUBY),
      ]
    end
    let(:platforms) { [Gem::Platform::RUBY] }
    let(:bundler_version) { Gem::Version.new("1.12.0.rc.2") }
    let(:ruby_version) { "ruby 2.1.3p242" }
    let(:lockfile_path) { Bundler::SharedHelpers.relative_lockfile_path }
    let(:rake_sha256_checksum) do
      Bundler::Checksum.from_lock(
        "sha256=814828c34f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e8",
        "#{lockfile_path}:20:17"
      )
    end
    let(:rake_checksums) { [rake_sha256_checksum] }

    shared_examples_for "parsing" do
      it "parses correctly" do
        expect(subject.valid?).to be(true)
        expect(subject.sources).to eq sources
        expect(subject.dependencies).to eq dependencies
        expect(subject.specs).to eq specs
        expect(Hash[subject.specs.map {|s| [s, s.dependencies] }]).to eq Hash[subject.specs.map {|s| [s, s.dependencies] }]
        expect(subject.platforms).to eq platforms
        expect(subject.bundler_version).to eq bundler_version
        expect(subject.ruby_version).to eq ruby_version
        rake_spec = specs.last
        checksums = subject.sources.last.checksum_store.to_lock(specs.last)
        expect(checksums).to eq("#{rake_spec.lock_name} #{rake_checksums.map(&:to_lock).sort.join(",")}")
      end
    end

    include_examples "parsing"

    it "records each source's spec names as its dependency names" do
      expect(subject.sources.map(&:dependency_names)).to eq([["peiji-san"], ["rake"]])
    end

    context "with Windows line endings" do
      let(:lockfile_contents) { super().gsub("\n", "\r\n") }
      include_examples "parsing"
    end

    context "when $/ is nil" do
      around do |example|
        separator = $/
        $/ = nil
        example.run
      ensure
        verbose = $VERBOSE
        $VERBOSE = nil
        $/ = separator
        $VERBOSE = verbose
      end

      include_examples "parsing"
    end

    context "when a spec has a content address" do
      let(:lockfile_contents) do
        <<~L
          GEM
            remote: https://rubygems.org/
            specs:
              mygem (1.0-x86_64-linux)

          PLATFORMS
            x86_64-linux

          DEPENDENCIES
            mygem

          CONTENT ADDRESSES
            mygem (1.0-x86_64-linux) abcdef1234 abi=3.4 sha256=abcdef1234f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e

          CHECKSUMS
            mygem (1.0-x86_64-linux) sha256=814828c34f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e8

          BUNDLED WITH
             4.1.0
        L
      end

      it "parses the platform, content address and Ruby ABI, keeping the platform full name" do
        spec = subject.specs.find {|s| s.name == "mygem" }

        expect(spec.platform).to eq(Gem::Platform.new("x86_64-linux"))
        expect(spec.full_name).to eq("mygem-1.0-x86_64-linux")
        expect(spec.content_addresses).to eq("abcdef1234" => "3.4")
        expect(spec.content_addressed_full_names).to eq(["mygem-1.0-abcdef1234"])
      end

      it "keeps the platform gem's checksum under the lock name and the content-addressed gem's checksum under its own full name" do
        spec = subject.specs.find {|s| s.name == "mygem" }
        store = subject.sources.first.checksum_store

        expect(store.to_lock(spec)).to eq("mygem (1.0-x86_64-linux) sha256=814828c34f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e8")
        expect(store.checksums_to_lock("mygem-1.0-abcdef1234")).to eq("sha256=abcdef1234f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e")
      end

      context "and a second row for the same content address carries a different checksum" do
        let(:bad_checksum) { "sha256=c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11" }
        let(:lockfile_contents) { super().sub("\nCHECKSUMS", "  mygem (1.0-x86_64-linux) abcdef1234 abi=3.4 #{bad_checksum}\n\nCHECKSUMS") }

        # Column 47 is where `sha256=` starts, after the Ruby ABI tag. (The message
        # says CHECKSUMS for every lockfile checksum, including these rows.)
        it "raises a security error pointing at both checksums" do
          expect { subject }.to raise_error(Bundler::SecurityError) do |e|
            expect(e.message).to include(<<~MESSAGE)
              Bundler found mismatched checksums. This is a potential security risk.
                mygem (1.0-x86_64-linux) sha256=abcdef1234f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e
                  from the lockfile CHECKSUMS at #{lockfile_path}:13:47
                mygem (1.0-x86_64-linux) #{bad_checksum}
                  from the lockfile CHECKSUMS at #{lockfile_path}:14:47
            MESSAGE
          end
        end
      end
    end

    context "when a content address row has a checksum but no Ruby ABI, as Bundler 4.1.0.beta wrote them" do
      let(:lockfile_contents) do
        <<~L
          GEM
            remote: https://rubygems.org/
            specs:
              mygem (1.0-x86_64-linux)

          PLATFORMS
            x86_64-linux

          DEPENDENCIES
            mygem

          CONTENT ADDRESSES
            mygem (1.0-x86_64-linux) abcdef1234 sha256=abcdef1234f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e

          BUNDLED WITH
             4.1.0.beta3
        L
      end

      it "parses the address without a Ruby ABI and keeps its checksum under its own full name" do
        spec = subject.specs.find {|s| s.name == "mygem" }

        expect(spec.content_addresses).to eq("abcdef1234" => nil)
        expect(subject.sources.first.checksum_store.checksums_to_lock("mygem-1.0-abcdef1234")).to eq("sha256=abcdef1234f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e")
        expect(subject.ruby_abis).to be_empty
      end
    end

    context "with an ill-formed checksum on a content address row" do
      let(:lockfile_contents) do
        <<~L
          GEM
            remote: https://rubygems.org/
            specs:
              mygem (1.0-x86_64-linux)

          PLATFORMS
            x86_64-linux

          DEPENDENCIES
            mygem

          CONTENT ADDRESSES
            mygem (1.0-x86_64-linux) abcdef1234 abi=3.4 sha256=garbage

          BUNDLED WITH
             4.1.0
        L
      end

      it "raises a LockfileError pointing at the line" do
        expect { subject }.to raise_error(Bundler::LockfileError, /error occurred while evaluating #{Regexp.escape(lockfile_path)}:\d+:\d+/)
      end
    end

    context "when a platform row lists several content addresses" do
      let(:lockfile_contents) do
        <<~L
          GEM
            remote: https://rubygems.org/
            specs:
              mygem (1.0-x86_64-linux)

          PLATFORMS
            x86_64-linux

          DEPENDENCIES
            mygem

          CONTENT ADDRESSES
            mygem (1.0-x86_64-linux) abcdef1234 abi=4.0
            mygem (1.0-x86_64-linux) 0123456789
            othergem (2.0-x86_64-linux) 9876543210 abi=4.0

          RUBY ABIS
            3.4
            4.0

          BUNDLED WITH
             4.1.0
        L
      end

      it "keeps every content address on the single platform row, with a Ruby ABI only where the row carries one" do
        specs = subject.specs.select {|s| s.name == "mygem" }

        expect(specs.size).to eq(1)
        expect(specs.first.content_addresses).to eq("0123456789" => nil, "abcdef1234" => "4.0")
      end

      it "ignores a row for a gem that is not in the specs" do
        expect(subject.specs.map(&:name)).to eq(["mygem"])
      end

      it "parses the Ruby ABIs" do
        expect(subject.ruby_abis).to eq(["3.4", "4.0"])
      end
    end

    context "when a Ruby-platform suffix resembles a content address but no platform is present" do
      let(:lockfile_contents) do
        <<~L
          GEM
            remote: https://rubygems.org/
            specs:
              mygem (1.0-abcdef1234)

          PLATFORMS
            ruby

          DEPENDENCIES
            mygem

          BUNDLED WITH
             1.12.0.rc.2
        L
      end

      it "does not parse the suffix as a content address" do
        spec = subject.specs.find {|s| s.name == "mygem" }

        expect(spec.content_addresses).to be_empty
      end
    end

    context "without an OVERRIDES section" do
      it "reports no overrides section" do
        expect(subject.overrides).to be_nil
      end
    end

    context "with an OVERRIDES section" do
      let(:lockfile_contents) { super().sub("\nBUNDLED WITH", "\nOVERRIDES\n  \"rake\", version: \">= 10\"\n  :all, required_ruby_version: :ignore_upper\n\nBUNDLED WITH") }

      include_examples "parsing"

      it "parses the overrides" do
        expect(subject.overrides.map(&:to_lock)).to eq([%("rake", version: ">= 10"), %(:all, required_ruby_version: :ignore_upper)])
      end
    end

    context "with a malformed OVERRIDES line" do
      let(:lockfile_contents) { super().sub("\nBUNDLED WITH", "\nOVERRIDES\n  rake, version: >= 10\n\nBUNDLED WITH") }

      it "raises a LockfileError pointing at the line" do
        expect { subject }.to raise_error(Bundler::LockfileError, /error occurred while evaluating #{Regexp.escape(lockfile_path)}:\d+:\d+/)
      end
    end

    context "with an ill-formed requirement in an OVERRIDES line" do
      let(:lockfile_contents) { super().sub("\nBUNDLED WITH", "\nOVERRIDES\n  \"rake\", version: \"garbage\"\n\nBUNDLED WITH") }

      it "raises a LockfileError pointing at the line" do
        expect { subject }.to raise_error(Bundler::LockfileError, /error occurred while evaluating #{Regexp.escape(lockfile_path)}:\d+:\d+/)
      end
    end

    context "when an extra section is at the end" do
      let(:lockfile_contents) { super() + "\n\nFOO BAR\n  baz\n   baa\n    qux\n" }
      include_examples "parsing"
    end

    context "when an extra section is at the start" do
      let(:lockfile_contents) { "FOO BAR\n  baz\n   baa\n    qux\n\n" + super() }
      include_examples "parsing"
    end

    context "when an extra section is in the middle" do
      let(:lockfile_contents) { super().split(/(?=GEM)/).insert(1, "FOO BAR\n  baz\n   baa\n    qux\n\n").join }
      include_examples "parsing"
    end

    context "when a dependency has options" do
      let(:lockfile_contents) { super().sub("peiji-san!", "peiji-san!\n    foo: bar") }
      include_examples "parsing"
    end

    context "when the checksum is urlsafe base64 encoded" do
      let(:lockfile_contents) do
        super().sub(
          "sha256=814828c34f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e8",
          "sha256=gUgow08TFdfnt-gpUYRXfMTpabrWFWrAadAtY_WNgug="
        )
      end
      include_examples "parsing"
    end

    context "when the checksum is of an unknown algorithm" do
      let(:rake_sha512_checksum) do
        Bundler::Checksum.from_lock(
          "sha512=pVDn9GLmcFkz8vj1ueiVxj5uGKkAyaqYjEX8zG6L5O4BeVg3wANaKbQdpj/B82Nd/MHVszy6polHcyotUdwilQ==",
          "#{lockfile_path}:20:17"
        )
      end
      let(:lockfile_contents) do
        super().sub(
          "sha256=",
          "sha512=pVDn9GLmcFkz8vj1ueiVxj5uGKkAyaqYjEX8zG6L5O4BeVg3wANaKbQdpj/B82Nd/MHVszy6polHcyotUdwilQ==,sha256="
        )
      end
      let(:rake_checksums) { [rake_sha256_checksum, rake_sha512_checksum] }
      include_examples "parsing"
    end

    context "when the content does not contain any recognized lockfile sections" do
      let(:lockfile_contents) { "hello world\nlorem ipsum\n" }

      it "does not raise, is not valid, and deprecates" do
        parser = nil
        ui = record_ui { parser = described_class.new(lockfile_contents) }
        expect(ui.calls(:warn).map(&:size)).to eq([1])
        expect(ui.calls(:warn)[0][0]).to match(/does not appear to be a valid lockfile.*future version of Bundler/m)
        expect(parser.valid?).to be(false)
        expect(parser.specs).to eq([])
        expect(parser.dependencies).to eq({})
      end

      it "does not raise when strict: true, and still deprecates" do
        parser = nil
        ui = record_ui { parser = described_class.new(lockfile_contents, strict: true) }
        expect(ui.calls(:warn).map(&:size)).to eq([1])
        expect(ui.calls(:warn)[0][0]).to match(/does not appear to be a valid lockfile.*future version of Bundler/m)
        expect(parser.valid?).to be(false)
        expect(parser.specs).to eq([])
        expect(parser.dependencies).to eq({})
      end
    end

    context "when the content looks like a Gemfile DSL" do
      let(:lockfile_contents) { <<~G }
        source "https://rubygems.org"
        gem "rake"
      G

      it "does not raise, is not valid, and deprecates" do
        parser = nil
        ui = record_ui { parser = described_class.new(lockfile_contents) }
        expect(ui.calls(:warn).map(&:size)).to eq([1])
        expect(ui.calls(:warn)[0][0]).to match(/does not appear to be a valid lockfile.*future version of Bundler/m)
        expect(parser.valid?).to be(false)
        expect(parser.specs).to eq([])
        expect(parser.dependencies).to eq({})
      end

      it "does not raise when strict: true, and still deprecates" do
        parser = nil
        ui = record_ui { parser = described_class.new(lockfile_contents, strict: true) }
        expect(ui.calls(:warn).map(&:size)).to eq([1])
        expect(ui.calls(:warn)[0][0]).to match(/does not appear to be a valid lockfile.*future version of Bundler/m)
        expect(parser.valid?).to be(false)
        expect(parser.specs).to eq([])
        expect(parser.dependencies).to eq({})
      end
    end

    context "when the content is empty" do
      let(:lockfile_contents) { "" }

      it "does not raise and is valid" do
        expect { subject }.not_to raise_error
        expect(subject.valid?).to be(true)
      end
    end

    context "when a plugin source's plugin is not installed" do
      let(:lockfile_contents) { <<~L + super().sub("DEPENDENCIES\n", "DEPENDENCIES\n  private_gem!\n") }
        PLUGIN SOURCE
          remote: https://example.com/private
          type: not_installed_plugin_type
          specs:
            private_gem (1.2.3)

      L

      it "parses dependencies and specs using a placeholder source" do
        expect(subject.valid?).to be(true)
        expect(subject.dependencies.keys).to include("private_gem")
        expect(subject.dependencies.keys).to include("peiji-san")
        expect(subject.dependencies.keys).to include("rake")
        private_spec = subject.specs.find {|s| s.name == "private_gem" }
        expect(private_spec.version).to eq(v("1.2.3"))
        expect(private_spec.source).to be_a(Bundler::Plugin::UnloadedSource)
      end
    end

    context "when lockfile_path is given" do
      it "uses the provided path in error messages instead of looking up Bundler.default_lockfile" do
        # There is no Gemfile to look the default lockfile up with
        ENV["BUNDLE_GEMFILE"] = nil
        parser = described_class.new(lockfile_contents, lockfile_path: "custom/path.lock")
        expect(parser.valid?).to be(true)
        rake_spec = parser.specs.last
        checksum_store = parser.sources.last.checksum_store
        expected_checksum = Bundler::Checksum.from_lock(
          "sha256=814828c34f1315d7e7b7e8295184577cc4e969bad6156ac069d02d63f58d82e8",
          "custom/path.lock:20:17"
        )
        expect(checksum_store.to_lock(rake_spec)).to eq("#{rake_spec.lock_name} #{expected_checksum.to_lock}")

        other_checksum = Bundler::Checksum.from_lock("sha256=#{"c0ffee11" * 8}", "other.lock:1:1")
        expect { checksum_store.register(rake_spec, other_checksum) }.
          to raise_error(Bundler::SecurityError, %r{from the lockfile CHECKSUMS at custom/path\.lock:20:17$})
      end

      it "raises with the provided path when the lockfile contains merge conflicts" do
        expect do
          described_class.new("<<<<<<<\n", lockfile_path: "custom/path.lock")
        end.to raise_error(Bundler::LockfileError, %r{custom/path\.lock contains merge conflicts})
      end
    end

    context "when CHECKSUMS has duplicate checksums in the lockfile that don't match" do
      let(:bad_checksum) { "sha256=c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11c0ffee11" }
      let(:lockfile_contents) { super().split(/(?<=CHECKSUMS\n)/m).insert(1, "  rake (10.3.2) #{bad_checksum}\n").join }

      it "raises a security error" do
        expect { subject }.to raise_error(Bundler::SecurityError) do |e|
          expect(e.message).to eq <<~MESSAGE
            Bundler found mismatched checksums. This is a potential security risk.
              rake (10.3.2) #{bad_checksum}
                from the lockfile CHECKSUMS at #{lockfile_path}:20:17
              rake (10.3.2) #{rake_sha256_checksum.to_lock}
                from the lockfile CHECKSUMS at #{lockfile_path}:21:17

            To resolve this issue you can either:
              1. remove the matching checksum in #{lockfile_path}:21:17
              2. run `bundle install`
            or if you are sure that the new checksum from the lockfile CHECKSUMS at #{lockfile_path}:21:17 is correct:
              1. remove the matching checksum in #{lockfile_path}:20:17
              2. run `bundle install`

            To ignore checksum security warnings, disable checksum validation with
              `bundle config set --local disable_checksum_validation true`
          MESSAGE
        end
      end
    end
  end
end
