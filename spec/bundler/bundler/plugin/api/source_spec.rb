# frozen_string_literal: true

Bundler::TestCase.describe Bundler::Plugin::API::Source do
  let(:uri) { "uri://to/test" }
  let(:type) { "spec_type" }

  let(:source_class) do
    klass = Class.new
    klass.send :include, Bundler::Plugin::API::Source
    klass
  end

  subject(:source) { source_class.new("uri" => uri, "type" => type) }

  describe "attributes" do
    it "allows access to uri" do
      expect(source.uri).to eq("uri://to/test")
    end

    it "allows access to name" do
      expect(source.name).to eq("spec_type at uri://to/test")
    end
  end

  context "post_install" do
    it "calls Path::Installer's post_install" do
      build_lib "foo", path: lib_path("foo") do |s|
        s.executables = "foo"
      end

      spec = Bundler.load_gemspec_uncached(lib_path("foo/foo.gemspec"))
      spec.full_gem_path = lib_path("foo").to_s

      source.post_install(spec)

      expect(system_gem_path("bin/foo")).to exist
    end
  end

  context "install_path" do
    let(:uri) { "uri://to/a/repository-name" }
    let(:hash) { Digest(:SHA1).hexdigest(uri) }

    before do
      ENV["BUNDLE_GEMFILE"] = bundled_app_gemfile.to_s
    end

    it "returns basename with uri_hash" do
      expected = default_bundle_path("bundler/gems/repository-name-#{hash[0..11]}")
      expect(source.install_path).to eq(expected)
    end
  end

  context "to_lock" do
    it "returns the string with remote and type" do
      expected = <<~L
        PLUGIN SOURCE
          remote: #{uri}
          type: #{type}
          specs:
      L

      expect(source.to_lock).to eq(expected)
    end

    context "with additional options to lock" do
      before do
        source_class.define_method(:options_to_lock) { { "first" => "option" } }
      end

      it "includes them" do
        expected = <<~L
          PLUGIN SOURCE
            remote: #{uri}
            type: #{type}
            first: option
            specs:
        L

        expect(source.to_lock).to eq(expected)
      end
    end
  end

  describe "to_s" do
    it "returns the string with type and uri" do
      expect(source.to_s).to eq("plugin source for spec_type with uri uri://to/test")
    end
  end
end
