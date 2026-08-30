## Plans
- Prefer splitting larger work into phases that can be tested and committed separately.

## Commits
- Commit changes to master once you're done.
- Write a description to accompany the commit.

## C++ Coding
- Except for anonymous namespaces, do not define new top level namespaces -- everything should be directly within the desktop namespace or a namespace under it.

## Testing
- `ninja run` boots the boot disk and the two volumes; a plain ninja rebuilds all three.