import { Component, type ReactNode } from 'react';

interface Props {
  fallback: ReactNode;
  /** A new value clears the error, e.g. the path once the user leaves the page that failed. */
  resetKey?: string;
  children: ReactNode;
}

/** Shows `fallback` when something inside fails to load or render, instead of a blank app. */
export class ErrorBoundary extends Component<Props, { failed: boolean }> {
  state = { failed: false };

  static getDerivedStateFromError() {
    return { failed: true };
  }

  componentDidUpdate(prev: Props) {
    if (this.state.failed && prev.resetKey !== this.props.resetKey) this.setState({ failed: false });
  }

  render() {
    return this.state.failed ? this.props.fallback : this.props.children;
  }
}
