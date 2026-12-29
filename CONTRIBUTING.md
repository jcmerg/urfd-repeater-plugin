# Contributing

Questions and bugs go into an issue.

## Pull requests

- Changes come to `main` through a pull request.
- A pull request is merged when its checks pass: **build** with gcc and clang against urfd-ng's `main`, **check** (the host tests, plain and under AddressSanitizer and UndefinedBehaviorSanitizer) and **analyze** (CodeQL).
- One topic per pull request, with a commit message that says what changed and why.
- Captured packets in the tests have made-up IDs and callsigns.
- The plugins have a version of their own; they fit only the urfd-ng they are built against. The maintainer sets it for a release.

## Signed commits

Every commit on `main` is signed (GitHub shows it as **Verified**). Signing with the SSH key you already use for GitHub:

```sh
git config --global gpg.format ssh
git config --global user.signingkey ~/.ssh/id_ed25519.pub
git config --global commit.gpgsign true
```

Then add the same public key on GitHub under **Settings > SSH and GPG keys > New SSH key** with the key type **Signing Key** (a key added for authentication only does not verify signatures).

Commits made before that, still unsigned on your branch, can be signed afterwards and pushed again:

```sh
git rebase --exec 'git commit --amend --no-edit -S' origin/main
git push --force-with-lease
```

## License

Contributions are under the license of this repository, the GNU General Public License v3 or later ([LICENSE](LICENSE)).
