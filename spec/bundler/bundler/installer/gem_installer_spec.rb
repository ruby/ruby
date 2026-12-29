# frozen_string_literal: true

require "bundler/installer/gem_installer"

Bundler::TestCase.describe Bundler::GemInstaller do
  let(:definition) { Bundler::Definition.new(nil, [], Bundler::SourceList.new, {}) }
  let(:installer) { Bundler::Installer.new(bundled_app, definition) }
  let(:spec_source) do
    Class.new do
      attr_reader :installs

      def install(spec, **options)
        (@installs ||= []) << [spec, options]
        nil
      end
    end.new
  end
  let(:spec) do
    Gem::Specification.new("dummy", "0.0.1") {|s| s.source = spec_source }
  end
  let(:base_options) { { force: false, local: false, previous_spec: nil } }

  subject { described_class.new(spec, installer) }

  context "spec_settings is nil" do
    it "invokes install method with empty build_args" do
      subject.install_from_spec
      expect(spec_source.installs).to eq([[spec, base_options.merge(build_args: [])]])
    end
  end

  context "spec_settings is build option" do
    it "invokes install method with build_args" do
      Bundler.settings.temporary("build.dummy" => "--with-dummy-config=dummy")
      subject.install_from_spec
      expect(spec_source.installs).to eq([[spec, base_options.merge(build_args: ["--with-dummy-config=dummy"])]])
    end
  end

  context "spec_settings is build option with spaces" do
    it "invokes install method with build_args" do
      Bundler.settings.temporary("build.dummy" => "--with-dummy-config=dummy --with-another-dummy-config")
      subject.install_from_spec
      expect(spec_source.installs).to eq([[spec, base_options.merge(build_args: ["--with-dummy-config=dummy", "--with-another-dummy-config"])]])
    end
  end
end
