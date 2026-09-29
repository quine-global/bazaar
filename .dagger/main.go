// A Dagger module for building Bazaar the same way upstream CI does.
//
// Build() mirrors .gitlab-ci.yml's flatpak@x86_64 job: it runs flatpak-builder
// against build-aux/flatpak/io.github.kolunmi.Bazaar.json inside the same
// quay.io/gnome_infrastructure/gnome-runtime-images:gnome-51 image, which
// already bundles a matching org.gnome.Platform/Sdk//51 so the GTK4/libadwaita
// stack doesn't need to be compiled from source just to check that the app
// (and in particular src/bazaar-daemon.c) still builds.

package main

import (
	"context"

	"dagger/bazaar/internal/dagger"
)

const ciImage = "quay.io/gnome_infrastructure/gnome-runtime-images:gnome-51"

type Bazaar struct{}

// Build runs flatpak-builder against the app's own Flatpak manifest, the
// same way GitLab CI does, and returns the resulting build directory.
func (m *Bazaar) Build(
	ctx context.Context,
	// +defaultPath="."
	src *dagger.Directory,
) (*dagger.Container, error) {
	c := dag.Container().
		From(ciImage).
		WithUser("root").
		// The gnome-51 image pre-installs org.gnome.{Platform,Sdk}//51 into
		// the "build" user's per-user Flatpak install, keyed off $HOME. We
		// need root's capabilities for bwrap, but still want to see that
		// pre-baked runtime, so point HOME at the same place.
		WithEnvVariable("HOME", "/build").
		WithWorkdir("/src").
		WithDirectory("/src", src).
		WithExec([]string{
			"flatpak", "remote-add", "--user", "--if-not-exists",
			"flathub", "https://dl.flathub.org/repo/flathub.flatpakrepo",
		}).
		WithExec([]string{
			"flatpak-builder",
			"--user",
			"--force-clean",
			"--disable-rofiles-fuse",
			"--repo=repo",
			"build-dir",
			"build-aux/flatpak/io.github.kolunmi.Bazaar.json",
		}, dagger.ContainerWithExecOpts{
			// flatpak-builder shells out to bwrap per module, which needs
			// to create an unprivileged user namespace. Without this, that
			// fails with "No permissions to create a new namespace" inside
			// Dagger's own container sandbox.
			InsecureRootCapabilities: true,
		})

	_, err := c.Sync(ctx)
	return c, err
}
