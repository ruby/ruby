# frozen_string_literal: true

Bundler::TestCase.describe Spec::ExampleGroup do
  # Runs the examples of a group and returns the exception of each, if any.
  def run_group(&block)
    location = described_class::Location.new("#{tmp}/some_spec.rb", 1)
    described_class.create(["some group"], {}, location, &block).examples.to_h do |example|
      example.run(nil)
      [example.full_description, nil]
    rescue Exception => e # rubocop:disable Lint/RescueException
      [example.full_description, e]
    end
  end

  it "runs the hooks of the outer groups around those of the inner ones" do
    calls = []

    results = run_group do
      around do |example|
        calls << :around
        example.run
        calls << :around_end
      end
      before { calls << :before }
      after { calls << :after }

      context "inner" do
        before { calls << :inner_before }
        after { calls << :inner_after }

        it("works") { calls << :example }
      end
    end

    expect(results).to eq("some group inner works" => nil)
    expect(calls).to eq([:around, :before, :inner_before, :example, :inner_after, :after, :around_end])
  end

  it "evaluates a let once per example, and lets an inner group extend it" do
    seen = []

    run_group do
      let(:list) { ["outer"] }

      context "inner" do
        let(:list) { super() << "inner" }

        2.times { it("works") { seen << (list << "changed").dup << list } }
      end
    end

    expect(seen).to eq([%w[outer inner changed]] * 4)
  end

  it "passes the arguments to shared examples" do
    results = run_group do
      shared_examples("a number") do |number|
        it("is #{number}") { expect(value).to eq(number) }
      end

      it_behaves_like("a number", 1) { let(:value) { 1 } }
      it_behaves_like("a number", 2) { let(:value) { 1 } }
    end

    expect(results.keys).to eq(["some group behaves like a number is 1", "some group behaves like a number is 2"])
    expect(results.values.map(&:class)).to eq([NilClass, Spec::Expect::NotMet])
  end

  it "reports the first failure and still runs the remaining hooks" do
    calls = []

    results = run_group do
      after { calls << :first }
      after { raise "from after" }

      it("fails") { raise "from the example" }
      it("fails only in a hook") {}
    end

    expect(results.values.map(&:message)).to eq(["from the example", "from after"])
    expect(calls).to eq([:first, :first])
  end

  it "reports a failure in a before or an around hook" do
    results = run_group do
      context "before" do
        before { raise "from before" }
        it("does not run") { raise "from the example" }
      end

      context "around" do
        around do |example|
          example.run
          raise "from around"
        end
        it("runs") {}
      end
    end

    expect(results.values.map(&:message)).to eq(["from before", "from around"])
  end

  it "fails an example that calls exit, and skips one that calls skip" do
    results = run_group do
      it("exits") { exit }
      it("is skipped") { skip "not here" }
    end

    expect(results.values.map(&:class)).to eq([described_class::Exited, Test::Unit::OmittedError])
  end
end
