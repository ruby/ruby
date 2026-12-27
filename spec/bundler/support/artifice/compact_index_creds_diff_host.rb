# frozen_string_literal: true

require_relative "helpers/compact_index"

class CompactIndexCredsDiffHost < CompactIndexAPI
  helpers do
    def authorized?
      env["HTTP_AUTHORIZATION"] == "Basic dXNlcjpwYXNz"
    end

    def protected!
      return if authorized?
      headers "WWW-Authenticate" => %(Basic realm="Testing HTTP Auth")
      halt 401, "Not authorized\n"
    end
  end

  before do
    protected! unless request.path_info.include?("/no/creds/")
  end

  get "/gems/:id" do
    redirect "http://diffhost.test/no/creds/#{params[:id]}"
  end

  get "/no/creds/:id" do
    if request.host.include?("diffhost") && !env["HTTP_AUTHORIZATION"]
      File.binread("#{gem_repo1}/gems/#{params[:id]}")
    end
  end
end

require_relative "helpers/artifice"

Artifice.activate_with(CompactIndexCredsDiffHost)
