# AGENTS.md

## Before making changes

- Read [Contribution Rules](CONTRIBUTING.md) and follow its requirements.
- Check the relevant documentation and existing code patterns before editing.
- Keep changes focused and small, avoid unrelated refactoring or formatting.
- Do not choose an issue at random to fix.

## Project constraints

- Do not modify `scintilla/` or `lexilla/`.
- Do not submit refactoring-only or typo-fix-only changes. They will be rejected.
- Support Windows only, do not add support for other platforms.

## Validation

- Enable GitHub Actions on your fork.
- Submit a pull request only after all required build workflows pass.
- All workflow should not have any new compilers warnings.
- Code testing and validation is not enough. Run the relevant build and test it locally before opening a PR.
- Contributors must be able to explain, in their own words, every line of code in a patch they created with the help of an LLM.
- Do not spam pull requests. Submit a reasonable number of open pull requests, and wait before submitting new ones.

## Pull requests instructions

- You must use [pull request template](.github/pull_request_template.md).
- Contributors must manually check the confirmation box in the PR template.
- Link every PR to an issue using `fix #NNNNN`.
- Disclose AI assistance, including the model. If possible also the prompt.
- Disclose the use of an LLM in commits.
- Include AI agent as a co-author using a `Co-Authored-By` trailer.
- No redundant AI-generated PR description babble. Contributors must write PR descriptions themselves.
- Contributors must write comments and replies themselves.
- Do not "copy & paste" closed pull requests from other authors.
