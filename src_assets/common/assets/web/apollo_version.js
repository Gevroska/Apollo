const repository = 'Gevroska/Apollo';
export const releasesApi = `https://api.github.com/repos/${repository}/releases`;

class ApolloVersion {
  constructor(release = null, version = null) {
    if (release) {
      this.release = release;
      this.version = release.tag_name;
      this.versionName = release.name;
      this.versionTag = release.tag_tag;
    } else if (version) {
      this.release = null;
      this.version = version;
      this.versionName = null;
      this.versionTag = null;
    } else {
      throw new Error('Either release or version must be provided');
    }
    this.versionParts = this.parseVersion(this.version);
    this.versionMajor = this.versionParts ? this.versionParts[0] : null;
    this.versionMinor = this.versionParts ? this.versionParts[1] : null;
    this.versionPatch = this.versionParts ? this.versionParts[2] : null;
    this.isPrerelease = Number.isFinite(this.versionParts?.[4]);
  }

  downloadUrl(platform) {
    const releases = `https://github.com/${repository}/releases`;
    const tag = encodeURIComponent(this.version);
    const installer = `${releases}/download/${tag}/Apollo-${tag.replace(/^v/, '')}.exe`;
    if (platform === 'windows' && this.release?.assets?.some(asset => asset.browser_download_url === installer)) {
      return installer;
    }
    return `${releases}/tag/${tag}`;
  }

  parseVersion(version) {
    if (!version) {
      return null;
    }
    let v = version;
    if (v.indexOf("v") === 0) {
      v = v.substring(1);
    }

    const [mainVer, incrementalVer] = v.split('-');
    const [major, minor, patch, revision] = mainVer.split('.');
    const versionParts = [major, minor, patch].map(Number);
    // Keep the fourth release component separate from the prerelease sequence.
    versionParts.push(/^\d{1,5}$/.test(revision) ? Number(revision) : 0);
    if (incrementalVer) {
      const [prefix, verStr] = incrementalVer.split('.');
      if (prefix === 'alpha' || prefix === 'beta' || prefix === 'rc') {
        versionParts.push(['alpha', 'beta', 'rc'].indexOf(prefix), parseInt(verStr, 10));
      }
    }

    return versionParts;
  }

  isGreater(otherVersion, checkIncremental) {
    let otherVersionParts;
    if (otherVersion instanceof ApolloVersion) {
      otherVersionParts = otherVersion.versionParts;
    } else if (typeof otherVersion === 'string') {
      otherVersionParts = this.parseVersion(otherVersion);
    } else {
      throw new Error('Invalid argument: otherVersion must be a ApolloVersion object or a version string');
    }

    if (!this.versionParts || !otherVersionParts) {
      return false;
    }
    for (let i = 0; i < 4; i++) {
      if (this.versionParts[i] > otherVersionParts[i]) {
        return true;
      } else if (this.versionParts[i] < otherVersionParts[i]) {
        return false;
      }
    }
    if (checkIncremental) {
      const thisStage = this.versionParts[4] ?? Infinity;
      const otherStage = otherVersionParts[4] ?? Infinity;
      if (thisStage !== otherStage) return thisStage > otherStage;
      return this.versionParts[5] > otherVersionParts[5];
    }
    return false;
  }
}

export default ApolloVersion;
