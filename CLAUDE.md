## Comments
- Prefer clear, self-documenting code over comments.
- Keep comments as concise as possible.
- Don't explain why something changed from the way it used to be.

## Commits
- Commit changes to master once you're done.

## C++ Coding
- Except for anonymous namespaces, do not define new top level namespaces -- everything should be directly within the desktop namespace or a namespace under it.

## Testing
- `ninja run` boots the boot disk and the two volumes; a plain ninja rebuilds all three.